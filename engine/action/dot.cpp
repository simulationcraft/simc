// ==========================================================================
// Dedmonwakeen's Raid DPS/TPS Simulator.
// Send questions to natehieter@gmail.com
// ==========================================================================

#include "dot.hpp"
#include "action/action.hpp"
#include "action/action_state.hpp"
#include "player/player.hpp"
#include "player/stats.hpp"
#include "sim/expressions.hpp"
#include "sim/sim.hpp"
#include "sim/event.hpp"
#include "util/rng.hpp"

// Dot events

struct dot_t::dot_tick_event_t : public event_t
{
public:
  dot_tick_event_t( dot_t* d, timespan_t tick_time );

private:
  void execute() override;
  const char* name() const override
  {
    return "Dot Tick";
  }
  dot_t* dot;
};

// DoT End Event ===========================================================

struct dot_t::dot_end_event_t : public event_t
{
public:
  dot_end_event_t(dot_t* d, timespan_t time_to_end);

private:
  void execute() override;
  const char* name() const override
  {
    return "DoT End";
  }
  dot_t* dot;
};


// ==========================================================================
// Dot
// ==========================================================================

dot_t::dot_t( util::string_view n, player_t* t, player_t* s )
  : sim( *( t->sim ) ),
    ticking(),
    current_duration(),
    tick_time(),
    extra_time(),
    stack(),
    tick_event(),
    end_event(),
    target( t ),
    source( s ),
    current_action(),
    state(),
    current_tick(),
    max_stack(),
    name_str( n ),
    internal_id( s->get_dot_id( n ) )
{
}

// dot_t::~dot_t ============================================================

dot_t::~dot_t()
{
  // An aborted iteration can skip reset(). Delete the state directly since its action may already have been destroyed.
  delete state;
}

// dot_t::cancel ============================================================

void dot_t::cancel()
{
  if ( !ticking )
    return;

  last_tick();
  reset();
}

// dot_t::adjust_duration ===================================================

void dot_t::adjust_duration( timespan_t extra_seconds, timespan_t max_total_time, uint32_t state_flags,
                             bool count_as_refresh )
{
  if ( !ticking )
    return;
  if ( extra_seconds == 0_ms )
    return;

  if ( state_flags == (uint32_t)-1 )
    state_flags = current_action->snapshot_flags;

  if ( state_flags != 0 )
  {
    current_action->snapshot_internal(
        state, state_flags,
        current_action->type == ACTION_HEAL ? result_amount_type::HEAL_OVER_TIME : result_amount_type::DMG_OVER_TIME );
  }

  assert( end_event && "Dot is ticking but has no end event." );
  timespan_t remains = end_event->remains();

  if ( max_total_time > 0_ms )
  {
    timespan_t over_cap = remains + extra_seconds - max_total_time;
    if ( over_cap > 0_ms )
      extra_seconds -= over_cap;
  }

  if ( remains + extra_seconds <= 0_ms )
  {
    cancel();

    sim.print_log( "{} adjusts duration of {} on {} by {} second(s), removing it.", *source, *this, *target,
      extra_seconds );

    return;
  }

  current_duration += extra_seconds;
  extra_time += extra_seconds;

  timespan_t new_remains = remains + extra_seconds;
  if ( new_remains > remains )
  {
    end_event->reschedule( new_remains );
  }
  else if ( new_remains < remains )
  {
    event_t::cancel( end_event );
    end_event = make_event<dot_end_event_t>( sim, this, new_remains );
  }

  if ( count_as_refresh )
    current_action->stats->add_refresh( state->target );

  sim.print_log( "{} adjusts duration of {} on {} by {} second(s), remains={}.",
                 *source, *this, *target, extra_seconds, end_event->remains() );
}

// dot_t::refresh_duration ==================================================

void dot_t::refresh_duration( uint32_t state_flags )
{
  if ( !ticking )
    return;

  if ( state_flags == (uint32_t)-1 )
    state_flags = current_action->snapshot_flags;

  current_action->snapshot_internal(
      state, state_flags,
      current_action->type == ACTION_HEAL ? result_amount_type::HEAL_OVER_TIME : result_amount_type::DMG_OVER_TIME );

  refresh( current_action->composite_dot_duration( state ) );
}

/* Reset Dot
 */
void dot_t::reset()
{
  if ( ticking )
    source->remove_active_dot( this );

  event_t::cancel( tick_event );
  event_t::cancel( end_event );
  tick_time        = 0_ms;
  current_tick     = 0;
  stack            = 0;
  extra_time       = 0_ms;
  ticking          = false;
  current_duration = timespan_t::min();
  if ( state )
    action_state_t::release( state );
}

/* Trigger a dot with given duration.
 * Main function to start/refresh a dot
 */
void dot_t::trigger( timespan_t duration )
{
  assert( duration > 0_ms && "Dot Trigger with duration <= 0 seconds." );

  current_tick = 0;
  extra_time   = 0_ms;

  if ( ticking )
  {
    refresh( duration );
  }
  else
  {
    start( duration );
  }
}

void dot_t::decrement( int stacks = 1 )
{
  if ( max_stack == 0 || stack <= 0 )
    return;

  if ( stacks == 0 || stack <= stacks )
  {
    cancel();
  }
  else
  {
    stack -= stacks;

    if ( sim.debug )
      sim.out_debug.print( "{} decremented by {} to {} stacks",
                            *this, stacks, stack );
  }
}

void dot_t::increment(int stacks = 1)
{
  if (max_stack == 0 || stack <= 0 || stack == max_stack)
    return;

  if ( stack + stacks > max_stack )
  {
    stack = max_stack;
  }
  else
  {
    stack += stacks;

    if (sim.debug)
      sim.out_debug.print("{} incremented by {} to {} stacks",
        *this, stacks, stack);
  }
}

// For copying a DoT to a different target or cloning one DoT state onto another
// To copy one DoT state to another DoT on the same target, a copy_action must be provided
void dot_t::copy( player_t* destination, dot_copy_e copy_type, action_t* copy_action ) const
{
  if ( target == destination && ( !copy_action || copy_action == current_action ) )
    return;

  if ( !copy_action )
  {
    copy_action = current_action;
  }

  dot_t* other_dot = copy_action->get_dot( destination );
  // Copied dot, with the DOT_COPY_START method cancels the ongoing dot on the
  // target, and then starts a fresh dot on it with the source dot's (copied)
  // state
  if ( copy_type == DOT_COPY_START && other_dot->is_ticking() )
  {
    other_dot->cancel();
  }

  // Shared initialize for the target dot state, independent of the copying
  // method
  action_state_t* target_state = nullptr;
  if ( !other_dot->state )
  {
    target_state     = copy_action->get_state( state );
    other_dot->state = target_state;
  }
  else
  {
    target_state = other_dot->state;
    target_state->copy_state( state );
  }
  target_state->target = other_dot->target;
  target_state->action = copy_action;

  other_dot->current_action = copy_action;

  // Default behavior simply copies the current state of the source dot
  // (including duration) to the target and starts it
  if ( copy_type == DOT_COPY_START )
  {
    other_dot->trigger( remains() );
  }
  // If we don't start the copied dot from the beginning, we need to bypass a
  // lot of the dot scheduling logic, and simply do the minimum amount possible
  // to get the dot aligned with the source dot, both in terms of state, as
  // well as the remaining duration, and the remaining ongoing tick time.
  else
  {
    timespan_t new_duration;
    timespan_t old_remains;

    // Other dot is ticking, the cloning process will be a refresh
    if ( other_dot->is_ticking() )
    {
      old_remains = other_dot->remains();

      if ( copy_type == DOT_COPY_CLONE_NO_REFRESH )
      {
        // No additional duration granted from the normal refresh process
        new_duration = remains();
      }
      else
      {
        // The new duration is computed through our normal refresh duration
        // method. End result (by default) will be source_remains + min(
        // target_remains, 0.3 * source_remains )
        new_duration = copy_action->calculate_dot_refresh_duration(
          other_dot, remains() );
      }

      assert( other_dot->end_event && other_dot->tick_event );

      // Cancel target's ongoing events, we are about to re-do them
      event_t::cancel( other_dot->end_event );
      event_t::cancel( other_dot->tick_event );
    }
    // No target dot ticking, just copy the source's remaining time
    else
    {
      new_duration = remains();

      // Add an active dot on the source, since we are starting a new one
      source->add_active_dot( other_dot );
    }

    sim.print_log( "{} cloning {} from {} to {} on {}: source_remains={:.3f} target_remains={:.3f} target_duration={:.3f}",
                   *current_action->player, *current_action, *target, *copy_action, *destination,
                   remains().total_seconds(), old_remains.total_seconds(), new_duration.total_seconds() );

    other_dot->current_duration = new_duration;
    other_dot->current_tick     = current_tick;
    other_dot->extra_time       = 0_ms;
    other_dot->tick_time        = tick_time;
    other_dot->stack            = stack;

    other_dot->ticking   = true;
    other_dot->end_event = make_event<dot_end_event_t>( sim, other_dot, new_duration );

    // The clone may happen on tick, or mid tick. If it happens on tick, the
    // source dot will not have a new tick event scheduled yet, so the tick
    // time has to be based on the action's tick time. If cloning happens mid
    // tick, we just use the remaining tick time of the source for the tick
    // time. Tick time will be recalculated on the next tick, implicitly
    // syncing it to the source's tick time.
    timespan_t new_tick_time;
    if ( tick_event )
      new_tick_time = tick_event->remains();
    else
      new_tick_time = other_dot->tick_time = other_dot->current_action->tick_time( other_dot->state );

    other_dot->tick_event =
        make_event<dot_tick_event_t>( sim, other_dot, new_tick_time );
  }
}

// dot_t::create_expression =================================================
namespace {

struct dot_expr_t : public expr_t
{
  dot_t* static_dot;
  action_t* action, * source_action;
  bool dynamic;
  target_specific_t<dot_t> specific_dot;

  dot_expr_t( util::string_view n, dot_t* d, action_t* a, action_t* sa, bool dy )
    : expr_t( n ),
      static_dot( d ),
      action( a ),
      source_action( sa ),
      dynamic( dy ),
      specific_dot( false )
  {
  }

  // Note, the target of the dot is sourced from the action (APL line) we are creating this action
  // for. This is required so that cycle_targets and target_if work properly in the cases where
  // the option is used on a line where the dot expression refers to a completely different
  // action.
  dot_t* dot()
  {
    if ( !dynamic )
      return static_dot;

    player_t* dot_target = source_action->get_expression_target();

    action->player->get_target_data( dot_target );

    dot_t*& dot = specific_dot[ dot_target ];
    if ( !dot )
      dot = action->get_dot( dot_target );

    return dot;
  }
};

template <typename Fn>
struct fn_dot_expr_t final : public dot_expr_t
{
  Fn fn;

  template <typename T = Fn>
  fn_dot_expr_t( util::string_view n, dot_t* d, action_t* a, action_t* sa, bool dy, T&& fn )
    : dot_expr_t( n, d, a, sa, dy ), fn( std::forward<T>( fn ) )
  { }

  double evaluate() override
  {
    return coerce( fn( dot() ) );
  }
};

} // anon namespace

std::unique_ptr<expr_t> dot_t::create_expression( dot_t* dot, action_t* action, action_t* source_action,
                                  util::string_view name_str, bool dynamic )
{
  if (!dynamic)
  {
    assert(dot && "dot expression are either dynamic or need a static dot");
  }
  if (dynamic)
  {
    assert( action && "dynamic dot expressions require a action.");
  }

  auto make_dot_expr = [dot, action, source_action, dynamic]( util::string_view n, auto&& fn ) {
    using Fn = decltype(fn);
    return std::make_unique<fn_dot_expr_t<std::decay_t<Fn>>>(
            n, dot, action, source_action, dynamic, std::forward<Fn>( fn ) );
  };

  if ( name_str == "ticks" )
  {
    return make_dot_expr( "dot_ticks",
      []( dot_t* dot ) {
        return dot->current_tick;
      } );
  }
  else if ( name_str == "extended_time" )
  {
    return make_dot_expr( "dot_extended_time",
      []( dot_t* dot ) {
        return dot->extra_time;
      } );
  }
  else if ( name_str == "duration" )
  {
    return make_dot_expr( "dot_duration",
      []( dot_t* dot ) {
        if ( !dot->state )
          return 0_ms; // DoT isn't active, return 0. Doing otherwise would
                       // require some effort.
        return dot->current_action->composite_dot_duration( dot->state );
      } );
  }
  else if ( name_str == "refreshable" )
  {
    return make_dot_expr( "dot_refresh",
      [state = std::unique_ptr<action_state_t>()]( dot_t* dot ) mutable {
        // No dot up, thus it'll be refreshable (to full duration)
        if ( dot == nullptr || !dot->is_ticking() )
        {
          return true;
        }

        if ( !state )
        {
          state.reset( dot->current_action->get_state() );
        }

        dot->current_action->snapshot_state( state.get(), result_amount_type::DMG_OVER_TIME );
        timespan_t new_duration =
            dot->current_action->composite_dot_duration( state.get() );

        return dot->current_action->dot_refreshable( dot, new_duration );
      } );
  }
  else if ( name_str == "remains" )
  {
    return make_dot_expr( "dot_remains",
      []( dot_t* dot ) {
        return dot->remains();
      } );
  }
  else if ( name_str == "tick_dmg" )
  {
    return make_dot_expr( "dot_tick_dmg",
      [state = std::unique_ptr<action_state_t>()]( dot_t* dot ) mutable {
        if ( !dot->state )
          return 0.0;

        if ( !state )
        {
          state.reset( dot->current_action->get_state() );
        }
        state->copy_state( dot->state );
        state->result = RESULT_HIT;
        return state->action->calculate_tick_amount( state.get(), dot->current_stack() );
      } );
  }
  else if ( name_str == "crit_dmg" )
  {
    return make_dot_expr( "dot_crit_dmg",
      [state = std::unique_ptr<action_state_t>()]( dot_t* dot ) mutable {
        if ( !dot->state )
          return 0.0;

        if ( !state )
        {
          state.reset( dot->current_action->get_state() );
        }
        state->copy_state( dot->state );
        state->result = RESULT_CRIT;
        return state->action->calculate_tick_amount( state.get(), dot->current_stack() );
      } );
  }
  else if ( name_str == "tick_time_remains" )
  {
    return make_dot_expr( "dot_tick_time_remain",
      []( dot_t* dot ) {
        return dot->time_to_next_tick();
      } );
  }
  else if ( name_str == "ticks_remain" )
  {
    return make_dot_expr( "dot_ticks_remain",
      []( dot_t* dot ) {
        return dot->ticks_left();
      } );
  }
  else if ( name_str == "ticks_remain_fractional" )
  {
    return make_dot_expr( "dot_ticks_remain_fractional",
      []( dot_t* dot ) {
        return dot->ticks_left_fractional();
      } );
  }
  else if ( name_str == "ticking" )
  {
    return make_dot_expr( "dot_ticking",
      []( dot_t* dot ) {
        return dot->is_ticking();
      } );
  }
  else if ( name_str == "spell_power" )
  {
    return make_dot_expr( "dot_spell_power",
      []( dot_t* dot ) {
        return dot->state ? dot->state->composite_spell_power() : 0;
      } );
  }
  else if ( name_str == "attack_power" )
  {
    return make_dot_expr( "dot_attack_power",
      []( dot_t* dot ) {
        return dot->state ? dot->state->composite_attack_power() : 0;
      } );
  }
  else if ( name_str == "multiplier" )
  {
    return make_dot_expr( "dot_multiplier",
      []( dot_t* dot ) {
        return dot->state ? dot->state->ta_multiplier : 0;
      } );
  }
  else if ( name_str == "pmultiplier" )
  {
    return make_dot_expr( "dot_pmultiplier",
      []( dot_t* dot ) {
        return dot->state ? dot->state->persistent_multiplier : 0;
      } );
  }
  else if ( name_str == "haste_pct" )
  {
    return make_dot_expr( "dot_haste_pct",
      []( dot_t* dot ) {
        return dot->state ? ( 1.0 / dot->state->haste - 1.0 ) * 100 : 0;
      } );
  }
  else if ( name_str == "haste_pct_next_tick" )
  {
    return make_dot_expr( "dot_haste_pct_next_tick",
                          [ state = std::unique_ptr<action_state_t>() ]( dot_t* dot ) mutable {
      if ( dot == nullptr || !dot->is_ticking() || !dot->state )
        return 0.0;

      if ( !state )
      {
        state.reset( dot->current_action->get_state() );
      }
      state->copy_state( dot->state );
      dot->current_action->update_state( state.get(), result_amount_type::DMG_OVER_TIME );
      return state.get() ? ( 1.0 / state.get()->haste - 1.0 ) * 100 : 0;
    } );
  }
  else if ( name_str == "current_ticks" )
  {
    return make_dot_expr( "dot_current_ticks",
      []( dot_t* dot ) {
        return dot->num_ticks();
      } );
  }
  else if ( name_str == "crit_pct" )
  {
    return make_dot_expr( "dot_crit_pct",
      []( dot_t* dot ) {
        return dot->state ? dot->state->crit_chance * 100.0 : 0;
      } );
  }
  else if ( name_str == "stack" )
  {
    return make_dot_expr( "dot_stack",
      []( dot_t* dot ) {
        return dot->current_stack();
      } );
  }
  else if (name_str == "max_stacks")
  {
    return make_dot_expr( "dot_max_stacks",
      []( dot_t* dot ) {
        return dot->max_stack;
      } );
  }
  else if ( name_str == "active_dots" )
  {
    return make_dot_expr( "dot_active_dots", 
      []( dot_t* dot ) {
      if ( !dot || !dot->current_action )
        return 0u;

      return dot->source->get_active_dots( dot->current_action->get_dot( nullptr ) );
    } );
  }

  return nullptr;
}

/* Remaining dot tick time
 */
timespan_t dot_t::remains() const
{
  if ( !ticking || !end_event )
    return 0_ms;
  return end_event->remains();
}

timespan_t dot_t::time_to_next_full_tick() const
{
  if ( !ticking || !tick_event )
    return 0_ms;
  return tick_event->remains();
}

timespan_t dot_t::time_to_tick() const
{
  if ( !ticking )
    return 0_ms;
  if ( !tick_event )
    // Full tick is currently being processed, return last known tick time.
    return tick_time;
  if ( !end_event )
    // Dot is ending, use partial tick duration.
    return tick_time - time_to_next_full_tick();

  // Other ticks occurring outside the tick_event/end_event (such as tick_zero)
  // did not use any DoT duration.
  return 0_ms;
}

double dot_t::ticks_left_fractional() const
{
  if ( !ticking || !end_event )
    return 0.0;

  if ( tick_event )
    return 1.0 + ( remains() - time_to_next_full_tick() ) / tick_time;
  else
    // If a tick is currently being processed, don't count it into remaining ticks.
    // Note that we can't use tick_time here, because it won't be updated to
    // tick_time( state ) until after a tick is scheduled.
    return remains() / current_action->tick_time( state );
}

int dot_t::num_ticks() const
{
  if ( !ticking )
    return 0;
  return current_tick + ticks_left();
}

double dot_t::get_tick_factor() const
{
  // If the dot isn't ending, default to 1.0. This ensures tick() from tick_zero
  // doesn't get partial tick reduction.
  if ( !ticking || end_event )
    return 1.0;
  return current_action->last_tick_factor( this, tick_time, tick_time - time_to_next_full_tick() );
}

/**
 * Check if channeling action should be interrupted and do so
 *
 * @return true if action gets interrupted
 */
bool dot_t::channel_interrupt()
{
  assert( ticking );
  if ( current_action->channeled )
  {
    bool interrupt = current_action->option.interrupt;
    if ( !interrupt )
    {
      auto&& expr = current_action->interrupt_if_expr;
      if ( expr )
      {
        interrupt = expr->success();
        sim.print_debug( "Dot interrupt expression check={}", interrupt );
      }
    }
    if ( !interrupt && current_action->player->one_button_mode
      && current_action->player->gcd_ready <= sim.current_time() )
    {
      // When using one_button_mode, channels should always be interrupted if possible.
      // TODO: This should happen exactly on the GCD instead of being aligned with a tick.
      interrupt = true;
    }
    if ( interrupt )
    {
      bool gcd_ready = current_action->player->gcd_ready <= sim.current_time();
      bool action_available = is_higher_priority_action_available();
      sim.print_debug( "Dot interrupt check: gcd_ready={} action_available={}.", gcd_ready, action_available );
      if ( ( gcd_ready || current_action->option.interrupt_immediate ) && action_available )
      {
        if ( current_action->option.interrupt_immediate )
        {
          current_action->interrupt_immediate_occurred = true;
        }

        // While an ability is channeling, the auto_attack is paused during execute
        // If we interrupt the channel, we need to unpause this early by the remaining delay time
        if ( !current_action->background && current_action->special && current_action->reset_auto_attack )
        {
          current_action->player->delay_auto_attacks( -remains() );
        }

        // cancel dot
        last_tick();
        return true;
      }
    }
  }

  return false;
}

/* Called each time the dot ticks.
 */
void dot_t::tick()
{
  if ( current_action->channeled )
  {
    // If the ability has an interrupt or chain-based option enabled, we need to dynamically regen
    // resources for the actor before the chain/interrupt processing is done.
    if ( current_action->player->resource_regeneration == regen_type::DYNAMIC&&
         ( current_action->option.chain || current_action->option.interrupt ||
           current_action->interrupt_if_expr || current_action->early_chain_if_expr ) )
    {
      current_action->player->do_dynamic_regen();
    }

    if ( ( current_action->interrupt_auto_attack || current_action->reset_auto_attack ) )
    {  // Channeled dots that interrupt auto attacks will also be interrupted by
      // the target running out of range.
      // This should capture most dot driver spells that require a target in
      // range, such as mind sear, while avoiding abilities like bladestorm that
      // do not.
      if ( sim.distance_targeting_enabled &&
           !current_action->execute_targeting( current_action ) )
      {
        current_action->cancel();
        return;
      }
    }
  }

  sim.print_debug( "{} ticks ({} of {}). duration={} time_to_tick={} remains={}", *this, current_tick, num_ticks(),
                   current_duration, time_to_tick(), remains() );

  current_action->tick( this );
}

/* Called when the dot expires, after the last tick() call.
 */
void dot_t::last_tick()
{
  sim.print_debug( "{} fades from {}", *this, *state->target );

  current_action->last_tick( this );
  reset();

  // If channeled, bring player back to life
  if ( current_action->channeled && !current_action->background &&
       current_action->player->arise_time > timespan_t::min() && !current_action->player->get_active_dots( this ) )
  {
    assert( !current_action->player->readying &&
            "Danger Will Robinson! Channeled foreground dot action is trying "
            "to schedule ready event for player already having one." );

    current_action->player->schedule_ready( 0_ms );
  }
}

void dot_t::schedule_tick()
{
  sim.print_debug( "{} schedules tick for {} on {}", *source, *this, *target );

  tick_time = current_action->tick_time( state );
  assert( tick_time > 0_ms && "A Dot needs a positive tick time!" );
  tick_event = make_event<dot_tick_event_t>( sim, this, tick_time );

  if ( current_action->channeled )
  {
    if ( current_tick > 0 && current_action->cancel_if_expr && current_action->cancel_if_expr->success() )
    {
      if ( sim.debug )
      {
        sim.out_debug.print( "{} '{}' cancel_if returns {}, cancelling channel",
          current_action->player->name(), current_action->signature_str,
          current_action->cancel_if_expr->eval() );
      }
      cancel();
      return;
    }

    // FIXME: Find some way to make this more realistic - the actor shouldn't
    // have to recast quite this early
    // Response: "Have to"?  It might be good to recast early - since the GCD
    // will end sooner. Depends on the situation. -ersimont
    auto&& expr = current_action->early_chain_if_expr;
    if ( ( ( current_action->option.chain && ticks_left() == 1 ) ||
           ( current_tick > 0 && expr && expr->success() &&
             current_action->player->gcd_ready <= sim.current_time() ) ) &&
         current_action->action_ready() && !is_higher_priority_action_available() )
    {
      // FIXME: We can probably use "source" instead of "action->player"

      current_action->player->channeling = nullptr;
      current_action->player->gcd_ready = sim.current_time() + current_action->gcd();
      current_action->set_target( target );

      if ( !current_action->quiet )
        current_action->player->sequence_add( current_action, target );

      current_action->execute();

      if ( current_action->result_is_hit( current_action->execute_state->result ) )
      {
        current_action->player->channeling = current_action;
        current_action->player->schedule_cwc_ready( 0_ms );
      }
      else
      {
        cancel();
      }
    }
    else
    {
      current_action->player->channeling = current_action;
    }
  }
}

double dot_t::tick_damage_over_time( timespan_t dur, int stacks ) const
{
  if ( !ticking || ( dur != timespan_t::min() && dur <= 0_ms ) )
    return 0.0;

  action_state_t* as = current_action->get_state( state );

  assert( as && "Dot tick damage calculation requires a valid action state." );

  current_action->calculate_tick_amount( as, stacks == -1 ? current_stack() : stacks );

  double tick_base_damage = as->result_raw;
  double ticks;

  // calculate for full remaining dot
  if ( dur == timespan_t::min() )
  {
    ticks = ticks_left_fractional();
  }
  else
  {
    timespan_t dot_tick_time = current_action->tick_time( as );

    ticks = dur / dot_tick_time;
  }

  double damage = ticks * tick_base_damage;

  action_state_t::release( as );

  if ( sim.debug )
  {
    sim.print_debug( "{} {} on {} tick damage over time: tick_base_damage={} ticks={} total={}", *source, *this,
                     *target, tick_base_damage, ticks, damage );
  }

  return damage;
}

double dot_t::tick_damage_over_remaining_time( int stacks ) const
{
  return tick_damage_over_time( timespan_t::min(), stacks );
}

void dot_t::start( timespan_t duration )
{
  current_duration = duration;

  ticking = true;
  stack   = 1;

  end_event = make_event<dot_end_event_t>( sim, this, current_duration );

  sim.print_debug( "{} starts {} on {} with duration={}", *source, *this, *target, duration );

  state->original_x = target->x_position;
  state->original_y = target->y_position;

  source->add_active_dot( this );

  schedule_tick();
  check_tick_zero( true );

}

/* Precondition: ticking == true
 */
void dot_t::refresh( timespan_t duration )
{
  current_duration =
      current_action->calculate_dot_refresh_duration( this, duration );

  if ( stack < max_stack )
    stack++;

  assert( end_event && "Dot is ticking but has no end event." );
  timespan_t remaining_duration = end_event->remains();
  if ( current_duration > remaining_duration )
  {
    end_event->reschedule( current_duration );
  }
  else if ( current_duration < remaining_duration )
  {
    event_t::cancel( end_event );
    end_event = make_event<dot_end_event_t>( sim, this, current_duration );
  }

  check_tick_zero( false );

  if ( sim.debug )
    sim.print_debug( "{} refreshes {} ({}) on {}{}. old_remains={} refresh_duration={} duration={}", *source, *this,
                     stack, *target, current_action->dot_refreshable( this, duration ) ? " (no penalty)" : "",
                     remaining_duration, duration, current_duration );

  current_action->stats->add_refresh( state->target );
}

void dot_t::check_tick_zero( bool start )
{
  if ( current_action->tick_zero || ( current_action->tick_on_application && start ) )
  {
    tick();
  }
}

bool dot_t::is_higher_priority_action_available() const
{
  assert( current_action->action_list );

  auto player = current_action->player;
  auto apl = current_action->interrupt_global ? player->active_action_list : current_action->action_list;

  player->visited_apls_ = 0;
  // Look for a higher priority action, unless one_button_mode is enabled, in which case lower priority actions are also okay.
  auto action = player->select_action( *apl, execute_type::FOREGROUND, player->one_button_mode ? nullptr : current_action );
  if ( action && action->internal_id != current_action->internal_id && sim.debug )
  {
    sim.out_debug.print( "{} action available for context {}: {}", player->name(),
      current_action->signature_str, action->signature_str );
  }
  return action != nullptr && action->internal_id != current_action->internal_id;
}

void dot_t::reschedule_tick()
{
  if ( !tick_event )
    return;

  timespan_t elapsed = tick_time - time_to_next_full_tick();
  tick_time = std::max( elapsed, current_action->tick_time( state ) );

  timespan_t new_tick_remains = tick_time - elapsed;
  timespan_t old_tick_remains = tick_event->remains();

  sim.print_debug( "{} reschedules current tick. old_tick_remains={} new_tick_remains={}",
                   *this, old_tick_remains, new_tick_remains );

  if ( new_tick_remains < old_tick_remains )
  {
    event_t::cancel( tick_event );
    tick_event = make_event<dot_tick_event_t>( sim, this, new_tick_remains );
  }
  else if ( new_tick_remains > old_tick_remains )
  {
    tick_event->reschedule( new_tick_remains );
  }
}

void dot_t::adjust( double coefficient )
{
  if ( !ticking )
    return;

  timespan_t new_tick_remains = time_to_next_full_tick() * coefficient;
  timespan_t new_dot_remains  = remains() * coefficient;
  timespan_t new_duration     = current_duration * coefficient;

  if ( sim.debug )
  {
    sim.out_debug.printf(
        "%s adjusts dot %s (on %s): duration=%.3f -> %.3f, next_tick=%.3f -> "
        "%.3f, ends=%.3f -> %.3f",
        current_action->player->name(), current_action->name(), target->name(),
        current_duration.total_seconds(), new_duration.total_seconds(),
        tick_event->occurs().total_seconds(),
        ( sim.current_time() + new_tick_remains ).total_seconds(),
        end_event->occurs().total_seconds(),
        ( sim.current_time() + new_dot_remains ).total_seconds() );
  }

  event_t::cancel( tick_event );
  event_t::cancel( end_event );

  current_duration = new_duration;
  tick_time        = tick_time * coefficient;
  tick_event       = make_event<dot_tick_event_t>( sim, this, new_tick_remains );
  end_event        = make_event<dot_end_event_t>( sim, this, new_dot_remains );
}

void dot_t::adjust_full_ticks( double coefficient )
{
  if ( !ticking || target->is_sleeping() )
    return;

  // Always at least 1 tick left (even if we would round down before the last partial)
  int rounded_full_ticks_left = std::max( static_cast<int>( std::round( current_duration / current_action -> tick_time( state ) ) ) - current_tick, 1 );

  timespan_t elapsed     = tick_time - time_to_next_full_tick();
  timespan_t tick_occurs = tick_event->occurs();
  timespan_t end_occurs  = end_event->occurs();

  // Update the current state of the DoT to ensure we update the haste values for the snapshot
  // 2022-03-06 -- Exsanguinate casts don't currently update the snapshot and rely on tick scheduling
  if ( !current_action->player->bugs )
  {
    current_action->update_state( this->state, current_action->amount_type( this->state, true ) );
  }

  timespan_t new_dot_remains  = remains() * coefficient;
  timespan_t new_duration     = current_duration * coefficient;
  timespan_t new_tick_time    = tick_time * coefficient;
  timespan_t new_tick_remains = new_dot_remains - ( rounded_full_ticks_left - 1 ) * new_tick_time;

  event_t::cancel( tick_event );
  if ( new_tick_remains <= 0_ms )
  {
    tick_time = elapsed;
    current_tick++;
    tick();
    new_tick_remains += new_tick_time;
  }
  event_t::cancel( end_event );

  sim.print_log( "{} exsanguinates dot {} (on {}): duration={:.3f} -> {:.3f}, next_tick={:.3f} -> {:.3f}, ends={:.3f} -> {:.3f}",
                 *current_action->player, *current_action, *target,
                 current_duration.total_seconds(), new_duration.total_seconds(),
                 tick_occurs.total_seconds(), ( sim.current_time() + new_tick_remains ).total_seconds(),
                 end_occurs.total_seconds(), ( sim.current_time() + new_dot_remains ).total_seconds() );

  current_duration = new_duration;
  tick_time        = new_tick_time;
  tick_event       = make_event<dot_tick_event_t>( sim, this, new_tick_remains );
  end_event        = make_event<dot_end_event_t>( sim, this, new_dot_remains );
}

dot_t::dot_tick_event_t::dot_tick_event_t(dot_t* d, timespan_t tick_time ) :
  event_t(*d -> source, tick_time ),
  dot(d)
{
  sim().print_debug( "New DoT Tick Event: {} {} tick {}-of-{} tick_time={}", *d->source, *dot, dot->current_tick + 1,
                     dot->num_ticks(), tick_time );
}


void dot_t::dot_tick_event_t::execute()
{
  dot->tick_event = nullptr;
  dot->current_tick++;

  if ( dot->current_action->channeled &&
       dot->current_action->action_skill < 1.0 &&
       dot->remains() >= dot->current_action->tick_time( dot->state ) )
  {
    if ( rng().roll( std::max( 0.0, dot->current_action->action_skill - dot->current_action->player->current.skill_debuff ) ) )
    {
      dot->tick();
    }
  }
  else // No skill-check required
  {
    dot->tick();
  }

  // Some dots actually cancel themselves mid-tick. If this happens, we presume
  // that the cancel has been "proper", and just stop event execution here, as
  // the dot no longer exists.
  if ( !dot->is_ticking() )
    return;

  if ( !dot->current_action->consume_cost_per_tick( *dot ) )
  {
    return;
  }

  if ( dot->channel_interrupt() )
  {
    return;
  }

  // continue ticking
  dot->schedule_tick();
}

dot_t::dot_end_event_t::dot_end_event_t(dot_t* d, timespan_t time_to_end) :
  event_t(*d -> source, time_to_end),
  dot(d)
{
  sim().print_debug( "New DoT End Event: {} {} time_to_end={}", *d->source, *dot, time_to_end );
}

void dot_t::dot_end_event_t::execute()
{
  dot->end_event = nullptr;

  assert( dot->tick_event );
  if ( dot->time_to_next_full_tick() < dot->tick_time )
  {
    dot->current_tick++;
    dot->tick();
  }

  dot->current_action->consume_cost_per_tick( *dot );

  // If consume_cost_per_tick expires the DoT it also calls last_tick so we don't need to do it again
  if ( dot->state )
  {
    dot->last_tick();
  }
}

void sc_format_to( const dot_t& dot, fmt::format_context::iterator out )
{
  fmt::format_to( out, "Dot {}", dot.name_str );
}
