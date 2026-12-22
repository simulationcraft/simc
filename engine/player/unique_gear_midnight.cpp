// ==========================================================================
// Dedmonwakeen's Raid DPS/TPS Simulator.
// Send questions to natehieter@gmail.com
// ==========================================================================

#include "unique_gear_midnight.hpp"

#include "action/absorb.hpp"
#include "action/action.hpp"
#include "action/dot.hpp"
#include "buff/buff.hpp"
#include "dbc/data_enums.hh"
#include "dbc/item_database.hpp"
#include "dbc/spell_data.hpp"
#include "item/item.hpp"
#include "player/action_variable.hpp"
#include "player/actor_target_data.hpp"
#include "player/consumable.hpp"
#include "player/darkmoon_deck.hpp"
#include "player/ground_aoe.hpp"
#include "player/instant_absorb.hpp"
#include "player/pet_spawner.hpp"
#include "set_bonus.hpp"
#include "sim/cooldown.hpp"
#include "sim/proc.hpp"
#include "sim/proc_rng.hpp"
#include "sim/sim.hpp"
#include "unique_gear.hpp"
#include "unique_gear_helper.hpp"

namespace unique_gear::midnight
{
std::vector<unsigned> __mid_special_effect_ids;
wowv_t version_min = { 12 };
wowv_t version_max = { UINT8_MAX };

void reset_version_check()
{ version_min = { 12 }; version_max = { UINT8_MAX }; }

void set_min_version( wowv_t build )
{ version_min = build; }

void set_max_version( wowv_t build )
{ version_max = build; }

// from item_naming.inc
enum gem_color_e : unsigned
{
  GEM_PERIDOT = 14262,
  GEM_GARNET = 14276,
  GEM_LAPIS = 14277,
  GEM_AMETHYST = 14278,
  GEM_DIAMOND = 14279
};

static constexpr unsigned __gem_colors[] = { GEM_PERIDOT, GEM_GARNET, GEM_LAPIS, GEM_AMETHYST };
static constexpr util::span<const unsigned> gem_colors = util::make_span( __gem_colors );

// can be called via unqualified lookup
void register_special_effect( unsigned spell_id, custom_cb_t init_callback, bool fallback = false, bool passive = false )
{
  unique_gear::register_special_effect( spell_id, init_callback, fallback, passive, version_min, version_max );
  __mid_special_effect_ids.push_back( spell_id );
}

void register_special_effect( std::initializer_list<unsigned> spell_ids, custom_cb_t init_callback,
                              bool fallback = false, bool passive = false )
{
  for ( auto id : spell_ids )
    register_special_effect( id, init_callback, fallback, passive );
}

namespace consumables
{
// Food
static constexpr unsigned food_coeff_spell_id = 1219179;
using selector_fn = std::function<stat_e( const player_t*, util::span<const stat_e> )>;

struct selector_food_buff_t : public consumable_buff_t<stat_buff_t>
{
  bool highest;

  selector_food_buff_t( const special_effect_t& e, bool b )
    : consumable_buff_t( e.player, e.name(), e.driver() ), highest( b )
  {
    add_stat( secondary_ratings[ 0 ], e.stat_amount );

    set_chance( 1.0 );
  }

  void start( int s, double v, timespan_t d ) override
  {
    stats.front().stat =
      highest ? util::highest_stat( player, secondary_ratings ) : util::lowest_stat( player, secondary_ratings );

    consumable_buff_t::start( s, v, d );
  }
};

custom_cb_t selector_food( unsigned id, bool highest, double script_coefficient = 1.0, bool major = true )
{
  return [ = ]( special_effect_t& effect ) {
    effect.spell_id = id;

    auto coeff = effect.player->find_spell( food_coeff_spell_id );

    effect.stat_amount = coeff->effectN( 4 ).average( effect );
    if ( !major )
      effect.stat_amount *= coeff->effectN( 1 ).base_value() * 0.1;

    effect.stat_amount *= script_coefficient;

    effect.custom_buff = new selector_food_buff_t( effect, highest );
  };
}

custom_cb_t primary_food( unsigned id, stat_e stat, size_t primary_idx = 3, double script_coefficient = 1.0, bool major = true )
{
  return [ = ]( special_effect_t& effect ) {
    effect.spell_id = id;

    auto coeff = effect.player->find_spell( food_coeff_spell_id );

    auto buff = create_buff<consumable_buff_t<stat_buff_t>>( effect.player, effect.name(), effect.driver() );
    buff->set_chance( 1.0 );

    double coefficient = 1.0;
    coefficient *= script_coefficient;
    if ( !major )
      coefficient *= coeff->effectN( 1 ).base_value() * 0.1;

    if ( primary_idx )
    {
      auto _amt = coeff->effectN( primary_idx ).average( effect );
      buff->add_stat( effect.player->convert_hybrid_stat( stat ), _amt * coefficient );
    }

    if ( primary_idx == 3 )
    {
      auto _amt = coeff->effectN( 8 ).average( effect );
      buff->add_stat( STAT_STAMINA, _amt * coefficient );
    }

    effect.custom_buff = buff;
  };
}

custom_cb_t secondary_food( unsigned id, stat_e stat1, stat_e stat2 = STAT_NONE, double script_coefficient = 1.0 )
{
  return [ = ]( special_effect_t& effect ) {
    effect.spell_id = id;

    auto coeff = effect.player->find_spell( food_coeff_spell_id );

    auto buff = create_buff<consumable_buff_t<stat_buff_t>>( effect.player, effect.name(), effect.driver() );
    buff->set_chance( 1.0 );

    if ( stat2 == STAT_NONE )
    {
      auto _amt = coeff->effectN( 4 ).average( effect );
      buff->add_stat( stat1, _amt * script_coefficient );
    }
    else
    {
      auto _amt = coeff->effectN( 5 ).average( effect );
      buff->add_stat( stat1, _amt * script_coefficient );
      buff->add_stat( stat2, _amt * script_coefficient );
    }

    effect.custom_buff = buff;
  };
}
// Potions
// Draught of Rampant Abandon
// 1236998 driver & buff
// 1237154 AoE trigger (NYI)
void draught_of_rampant_abandon( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.driver(), effect.item )
    // TODO: RPPM is for the AoE trigger (NYI), disabling for now
    ->set_rppm( rppm_scale_e::RPPM_DISABLE );
}

// Potion of Recklessness
// 1236994 - driver & buff
void potion_of_recklessness( special_effect_t& effect )
{
  // The potion grants a positive buff to your highest secondary stat and
  // a negative buff to your lowest secondary stat.
  struct recklessness_t : public generic_proc_t
  {
    std::unordered_map<stat_e, buff_t*> pos_map, neg_map;

    recklessness_t( const special_effect_t& e ) : generic_proc_t( e, e.driver()->name_cstr(), e.driver() )
    {
      quiet = true;

      // create and populate bonus/penalty maps. penalties will get '_penalty' suffix and ' Penalty' for reporting
      create_all_stat_buffs( e, &data(), 0.0,
        []( std::string n, const spelleffect_data_t& e ) {
          return e.m_coefficient() < 0.0 ? fmt::format( "{}_penalty", n ) : n;
        },
        [ this ]( stat_e s, buff_t* b ) {
          if ( static_cast<stat_buff_t*>( b )->stats.front().amount < 0.0 )
            neg_map[ s ] = b->set_name_reporting( b->name_str_reporting + " Penalty" );
          else
            pos_map[ s ] = b;
        } );
    }

    void execute() override
    {
      generic_proc_t::execute();

      pos_map[ util::highest_stat( player, secondary_ratings ) ]->trigger();
      neg_map[ util::lowest_stat( player, secondary_ratings ) ]->trigger();
    }
  };

  effect.disable_buff();
  effect.execute_action = create_proc_action<recklessness_t>( "potion_of_recklessness", effect );
}

// Potion of Zealotry
// 1238443 Driver & buff
// 1237886 Damage Taken Debuff
// 1237158 Damage
// TODO: Does the debuff trigger before, or after the damage? Order will affect damage output
void potion_of_zealotry( special_effect_t& effect )
{
  struct burst_of_zealotry_t : public generic_proc_t
  {
    const special_effect_t& effect;
    player_t* last_target;
    double mul;

    burst_of_zealotry_t( const special_effect_t& e )
      : generic_proc_t( e, "burst_of_zealotry", 1237158 ),
        effect( e ),
        last_target( nullptr ),
        mul( e.driver()->effectN( 4 ).percent() )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 3 ).average( e );
      target_debuff             = e.driver()->effectN( 1 ).trigger();
    }

    double composite_da_multiplier( const action_state_t* s ) const override
    {
      double m = generic_proc_t::composite_da_multiplier( s );

      if ( auto debuff = find_debuff( s->target ) )
        m *= 1.0 + debuff->check() * mul;

      return m;
    }

    void impact( action_state_t* s ) override
    {
      generic_proc_t::impact( s );
      if ( s->target != last_target )
      {
        last_target = s->target;

        for ( auto& t : target_list() )
          if ( auto debuff = find_debuff( t ) )
            debuff->expire();
      }

      get_debuff( s->target )->trigger();
    }
  };

  auto buff = create_buff<buff_t>( effect.player, "potion_of_zealotry", effect.driver() )->set_rppm( RPPM_DISABLE );

  auto burst_of_zealotry            = new special_effect_t( effect.player );
  burst_of_zealotry->name_str       = "burst_of_zealotry_proc";
  burst_of_zealotry->spell_id       = effect.spell_id;
  burst_of_zealotry->cooldown_      = 0_ms; // Cooldown handled by the main special effect
  burst_of_zealotry->execute_action = create_proc_action<burst_of_zealotry_t>( "burst_of_zealotry", effect );
  effect.player->special_effects.push_back( burst_of_zealotry );

  auto zealotry_cb = new dbc_proc_callback_t( effect.player, *burst_of_zealotry );
  zealotry_cb->activate_with_buff( buff, true );

  effect.custom_buff = buff;
}
// Liquid Luster
// 1295132 driver
// 1295147 buff
void liquid_luster( special_effect_t& effect )
{
  if ( unique_gear::create_fallback_buffs( effect, { "liquid_luster", "lustrous_gleam" } ) )
    return;

  struct liquid_luster_buff_t : public buff_t
  {
    stat_buff_t* gleam;
    timespan_t gleam_period;

    liquid_luster_buff_t( player_t* p, std::string_view n, const special_effect_t& e )
      : buff_t( p, n, e.driver() ), gleam_period( e.driver()->effectN( 1 ).period() )
    {
      // ticks are scripted to allow for precombat usage
      set_period( 0_ms );
      set_refresh_behavior( buff_refresh_behavior::DURATION );

      gleam = create_buff<stat_buff_t>( player, e.trigger() )
        ->add_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 1 ).average( e ) );
    }

    void _tick()
    {
      gleam->trigger( remains() );
    }

    bool trigger( int s, double v, double c, timespan_t d ) override
    {
      // partial duration should only happen during precombat
      assert( !player->in_combat || d == timespan_t::min() || d == buff_duration() );

      auto ret = buff_t::trigger( s, v, c, d );
      if ( ret )
      {
        d = remains();

        // starts out with one stack on potion use
        int _initial_stack = static_cast<int>( ( buff_duration() - d ) / gleam_period ) + 1;
        gleam->trigger( _initial_stack, d );

        // determine how many full ticks are left
        int _full_ticks = static_cast<int>( d / gleam_period );
        if ( !_full_ticks )
          return ret;

        // determine how long the current partial tick (if any) will take
        timespan_t _partial_tick = d - gleam_period * _full_ticks;

        // final tick happens on expiration so we don't need to schedule it
        _full_ticks--;

        if ( _partial_tick > 0_ms )
        {
          if ( _full_ticks )
          {
            // trigger the partial then the remaining ticks
            make_event( *sim, _partial_tick, [ this, _full_ticks ] {
              _tick();
              make_repeating_event( *sim, gleam_period, [ this ] { _tick(); }, _full_ticks );
            } );
          }
          else
          {
            // trigger the partial only
            make_event( *sim, _partial_tick, [ this ] { gleam->trigger( remains() ); } );
          }

          return ret;
        }

        if ( _full_ticks )
          make_repeating_event( *sim, gleam_period, [ this ] { _tick(); }, _full_ticks );
      }

      return ret;
    }
  };

  effect.custom_buff = create_buff<liquid_luster_buff_t>( effect.player, "liquid_luster", effect );
}

// Alluring Nostrum
// 1295015 Driver & buff
// 1295019 damage
// 1295024 Slow
void alluring_nostrum( special_effect_t& effect )
{
  auto debuff = create_buff( effect.player, effect.driver()->effectN( 2 ).trigger(), effect.item );

  struct voidlash_salvo_t : public generic_proc_t
  {
    buff_t* debuff;
    voidlash_salvo_t( const special_effect_t& e, buff_t* d )
      : generic_proc_t( e, "voidlash_salvo", e.trigger() ), debuff( d )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
    }

    void execute() override
    {
      generic_proc_t::execute();
      debuff->trigger();
    }
  };

  auto buff = create_buff<buff_t>( effect.player, "alluring_nostrum", effect.driver() )->set_rppm( RPPM_DISABLE );

  auto voidlash_salvo            = new special_effect_t( effect.player );
  voidlash_salvo->name_str       = "voidlash_salvo_proc";
  voidlash_salvo->spell_id       = effect.spell_id;
  voidlash_salvo->cooldown_      = 0_ms;  // Cooldown handled by the main special effect
  voidlash_salvo->execute_action = create_proc_action<voidlash_salvo_t>( "voidlash_salvo", effect, debuff );
  effect.player->special_effects.push_back( voidlash_salvo );

  auto nostrum_cb = new dbc_proc_callback_t( effect.player, *voidlash_salvo );
  nostrum_cb->activate_with_buff( buff, true );

  effect.custom_buff = buff;
}

// 1262056 r1 driver
// 1262108 r1 dot
// 1262111 r2 driver
// 1262109 r2 dot
void laced_zoomshots( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Laced Zoomshots: Implemented using spell data which indicates it procs from all damage, not just auto-attacks. "
    "This has not be verified in-game." );

  effect.execute_action = create_proc_action<generic_proc_t>( "laced_zoomshots", effect, effect.trigger() );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1237009 r1 driver
// 1237010 r1 damage
// 1237012 r2 driver
// 1237013 r2 damage
void smugglers_enchanted_edge( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Smuggler's Enchanted Edge: Implemented assuming that coating both weapons will results in two indepedent procs. "
    "This has not be verified in-game." );

  auto dam = create_proc_action<generic_proc_t>( "smugglers_enchanted_edge", effect, effect.trigger() );
  dam->base_dd_min = dam->base_dd_max = effect.driver()->effectN( 1 ).average( effect );

  effect.execute_action = dam;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1262120 r1 driver
// 1262140 r1 missile
// 1262142 r1 aoe
// 1262141 r2 driver
// 1262147 r2 missile
// 1262146 r2 aoe
void weighted_boomshots( special_effect_t& effect )
{
  auto missile = create_proc_action<generic_proc_t>( "weighted_boomshots_missile", effect, effect.trigger() );

  // assumed to not split so use generic_proc_t and just set aoe = -1;
  auto aoe = create_proc_action<generic_proc_t>( "weighted_boomshots", effect, missile->data().effectN( 1 ).trigger() );
  aoe->aoe = -1;

  missile->dual = true;
  missile->impact_action = aoe;
  missile->stats = aoe->stats;  // just report the damage
  aoe->stats->action_list.push_back( missile );

  effect.execute_action = missile;

  new dbc_proc_callback_t( effect.player, effect );
}
}  // namespace consumables

namespace enchants
{
// Powerful Eversong Diamond
// 1258209 driver
void powerful_eversong_diamond( special_effect_t& effect )
{
  auto pct = effect.driver()->effectN( 1 ).base_value() * unique_gem_list( effect.player, gem_colors ).size();

  effect.player->register_passive_item_effect_override( effect.driver()->effectN( 2 ), pct );
  effect.player->register_passive_item_effect_override( effect.driver()->effectN( 3 ), pct );
  effect.player->parse_passive_item_effect( effect.driver() );
}

// Strength of Halazzi
// 1236733 Rank 1 Driver
// 1236734 Rank 2 Driver
// 1241721 RPPM
// 1241784 Damage
void strength_of_halazzi( special_effect_t& effect )
{
  effect.player->sim->error( IMPLEMENTATION_NOTES,
    "Strength of the Halazzi: Currently not penalized by tank role multiplier in-game, and implemented to match." );

  auto proc_data = effect.trigger()->effectN( 1 ).trigger();
  auto proc_value = effect.driver()->effectN( 1 ).average( effect );

  assert( proc_data->effectN( 1 ).subtype() == A_PERIODIC_DAMAGE );

  auto damage = create_proc_action<generic_proc_t>( "halazzis_claws", effect, proc_data );
  damage->base_td += proc_value;

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  // No Role Mult currently
  // damage->base_ta_multiplier *= role_mult( effect );

  effect.execute_action = damage;
  effect.spell_id = effect.trigger()->id();

  new dbc_proc_callback_t( effect.player, effect );
}

// 1236739 r1 driver
// 1236740 r2 driver
// 1241728 rppm
// 1242127 dot
// 1277263 unknonw (vfx?)
// 1242129 aoe
void flames_of_the_sindorei( special_effect_t& effect )
{
  struct phoenix_fire_t : public generic_proc_t
  {
    action_t* aoe;

    phoenix_fire_t( const special_effect_t& e, action_t* aoe )
      : generic_proc_t( e, "phoenix_fire", e.trigger()->effectN( 1 ).trigger() ), aoe( aoe )
    {
      assert( data().effectN( 1 ).subtype() == A_PERIODIC_DAMAGE );
    }

    void last_tick( dot_t* d ) override
    {
      generic_proc_t::last_tick( d );

      aoe->execute_on_target( d->target );
    }
  };

  auto dot_value = effect.driver()->effectN( 1 ).average( effect );
  auto aoe_value = effect.driver()->effectN( 2 ).average( effect );

  auto aoe = create_proc_action<generic_aoe_proc_t>( "phoenix_fire_aoe", effect, 1242129 );
  aoe->name_str_reporting = "AoE";
  aoe->base_dd_min += aoe_value;
  aoe->base_dd_max += aoe_value;

  auto dot = create_proc_action<phoenix_fire_t>( "phoenix_fire", effect, aoe );
  dot->base_td += dot_value;

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  dot->add_child( aoe );

  effect.execute_action = dot;
  effect.spell_id = effect.trigger()->id();

  new dbc_proc_callback_t( effect.player, effect );
}

void stat_weapon_enchant( special_effect_t& effect )
{
  auto proc_value = effect.driver()->effectN( 1 ).average( effect );
  auto proc_data = effect.trigger()->effectN( 1 ).trigger();
  auto proc_subtype = proc_data->effectN( 1 ).subtype();

  assert( proc_value && ( proc_subtype == A_MOD_RATING || proc_subtype == A_MOD_STAT ) );

  auto buff = create_buff<stat_buff_t>( effect.player, proc_data )
    ->add_stat_from_effect_type( proc_subtype, proc_value );

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  effect.custom_buff = buff;
  effect.spell_id = effect.trigger()->id();

  new dbc_proc_callback_t( effect.player, effect );
}

// Eyes of the Eagle
// 1236700 Driver rank 1
// 1236701 Driver rank 2
void eyes_of_the_eagle( special_effect_t& effect )
{
  effect.player->parse_passive_item_effect( effect.driver() );
}

// 1262295 r1 driver
// 1262294 r1 buff
// 1262298 r2 driver
// 1262299 r2 buff
void smugglers_lynxeye( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.trigger(), effect.item );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1262337 r1 driver
// 1262336 r1 buff
// 1262339 r2 driver
// 1262338 r2 buff
void farstriders_hawkeye( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.trigger(), effect.item );

  new dbc_proc_callback_t( effect.player, effect );
}

// Rite of the Hash'ey
// 1297651 Rank 1 Driver
// 1297652 Rank 2 Driver
// 1297654 RPPM
// 1297655 Jan'alai's Rite (Haste)
// 1297663 Halazzi's Rite (Crit)
// 1297664 Akil'zon's Rite (Mastery)
// 1297665 Nalorakk's Rite (Vers)
// The proc always grants the highest secondary stat, so "favors"
// is implemented as a guarantee while above the health threshold.
void rite_of_the_hashey( special_effect_t& effect )
{
  struct rite_of_the_hashey_cb_t final : public dbc_proc_callback_t
  {
    std::unordered_map<stat_e, buff_t*> rites;

    rite_of_the_hashey_cb_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> b )
      : dbc_proc_callback_t( e.player, e ), rites( std::move( b ) )
    {}

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      // Currently this always triggers a Crit buff on every single trigger. This will have 0 stats on it unless it
      // rolls crit. We can simulate this behaviour by expiring the crit buff with every trigger.
      // TODO: Fixed in 12.1.5
      if ( listener->dbc->wowv() < "12.1.5" )
        rites[ STAT_CRIT_RATING ]->expire();

      // The enchant favors the highest secondary stat while above 80% health. Instead of tracking
      // health, roll against the configured uptime for how often that condition is met.
      auto stat = rng().roll( listener->midnight_opts.rite_of_the_hashey_uptime )
                    ? util::highest_stat( listener, secondary_ratings )
                    : secondary_ratings[ rng().range( secondary_ratings.size() ) ];

      rites[ stat ]->trigger();
    }
  };

  auto proc_value = effect.driver()->effectN( 1 ).average( effect );

  std::unordered_map<stat_e, buff_t*> rites;

  for ( unsigned id : { 1297655u, 1297663u, 1297664u, 1297665u } )
  {
    auto rite_data = effect.player->find_spell( id );

    assert( rite_data->effectN( 1 ).subtype() == A_MOD_RATING );

    rites[ util::translate_rating_mod( rite_data->effectN( 1 ).misc_value1() ) ] =
      create_buff<stat_buff_t>( effect.player, rite_data )
        ->add_stat_from_effect_type( A_MOD_RATING, proc_value );
  }

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  effect.spell_id = effect.trigger()->id();

  new rite_of_the_hashey_cb_t( effect, std::move( rites ) );
}
}  // namespace enchants

namespace embellishments
{
// 1283697 Driver
// 1229511 rppm
// 1229746 buff
void arcanoweave_lining( special_effect_t& effect )
{
  // EffectN 2 percent goes to the player
  // EffectN 3 percent goes to the ally
  auto buff_amount = effect.driver()->effectN( 1 ).average( effect ) * effect.driver()->effectN( 2 ).percent();

  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1229746 ) )
                  ->add_stat_from_effect_type( A_MOD_STAT, buff_amount );

  // skip setup if callback has been created by already having another copy of the embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  struct arcanoweave_lining_cb_t : public dbc_proc_callback_t
  {
    stat_buff_t* buff;
    double ally_conversion_multiplier;

    arcanoweave_lining_cb_t( const special_effect_t& e, stat_buff_t* personal_buff )
      : dbc_proc_callback_t( e.player, e ),
        buff( personal_buff ),
        ally_conversion_multiplier( e.driver()->effectN( 3 ).percent() / e.driver()->effectN( 2 ).percent() )
    {}

    buff_t* create_debuff( player_t* t ) override
    {
      // don't cache in ctor so we can grab double value for double embellishment
      auto ally_stat_amount = buff->stats.front().amount * ally_conversion_multiplier;

      return make_buff<stat_buff_t>( actor_pair_t( t, listener ), "arcanoweave_insight_ally", &buff->data() )
        ->set_stat_from_effect_type( A_MOD_STAT, ally_stat_amount )
        ->set_name_reporting( "Ally" );
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      buff->trigger();

      if ( effect.player->sim->player_non_sleeping_list.size() > 1 && !effect.player->sim->single_actor_batch )
      {
        auto allies = effect.player->sim->player_non_sleeping_list.data();  // make a copy
        range::erase_remove( allies, [ p = effect.player ]( player_t* t ) { return t->is_pet() || t == p; } );

        if ( !allies.empty() )
          get_debuff( rng().range( allies ) )->trigger();
      }
    }
  };

  effect.spell_id = effect.trigger()->id();

  new arcanoweave_lining_cb_t( effect, buff );
}

// 1241711 driver
// 1230364 rppm driver
// 1230366 buff
void sunfire_silk_lining( special_effect_t& effect )
{
  auto stat_amount = effect.driver()->effectN( 1 ).average( effect );

  auto buff = create_buff<stat_buff_t>( effect.player, effect.trigger()->effectN( 1 ).trigger() )
    ->add_stat_from_effect_type( A_MOD_STAT, stat_amount );

  // skip setup if callback has been created by already having another copy of the embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  effect.custom_buff = buff;
  effect.spell_id    = effect.trigger()->id();

  new dbc_proc_callback_t( effect.player, effect );
}

// 1244238 driver
// 1259213 rppm driver
// 1259216 damage missile
// 1259218 damage
// 1259229 buff missile
// 1259230 buff
void devouring_banding( special_effect_t& effect )
{
  auto proc_damage = effect.driver()->effectN( 1 ).average( effect );

  struct seized_power_t : public generic_proc_t
  {
    std::unordered_map<stat_e, buff_t*> buffs;

    seized_power_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> map )
      : generic_proc_t( e, "seized_power", 1259229 ), buffs( std::move( map ) )
    {
      quiet = true;
    }

    void impact( action_state_t* ) override
    {
      auto stat = util::highest_stat( player, secondary_ratings );
      for ( auto [ s, b ] : buffs )
      {
        if ( s == stat )
          b->trigger();
        else
          b->expire();
      }
    }
  };

  // 1259213 damage driver
  // 1259216 missile
  // 1259218 damage
  struct devouring_bolt_t : public generic_proc_t
  {
    devouring_bolt_t( const special_effect_t& e ) : generic_proc_t( e, "devouring_bolt_missile", 1259216 )
    {
      dual = true;

      impact_action = create_proc_action<generic_proc_t>( "devouring_bolt", e, data().effectN( 1 ).trigger() );
      stats = impact_action->stats;  // report the damage only
      impact_action->stats->action_list.push_back( this );
    }
  };

  std::unordered_map<stat_e, buff_t*> buffs;

  create_all_stat_buffs( effect, effect.player->find_spell( 1259230 ), 0, [ &buffs ]( stat_e s, buff_t* b ) {
    buffs[ s ] = b;
  } );

  auto damage = create_proc_action<devouring_bolt_t>( "devouring_bolt_missile", effect );
  damage->base_dd_min += proc_damage;
  damage->base_dd_max += proc_damage;

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  auto buff_action = create_proc_action<seized_power_t>( "seized_power", effect, buffs );

  damage->base_multiplier *= role_mult( effect );

  effect.spell_id = effect.trigger()->id();

  // TODO: Can this proc off of self damage?
  effect.player->callbacks.register_callback_trigger_function(
    effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION, []( auto, const auto&, player_t* t, auto, auto ) {
      return t->is_enemy();
    } );

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ damage, buff_action ]( auto, auto, player_t* t, auto ) {
      assert( t->is_enemy() );
      damage->execute_on_target( t );
      buff_action->execute_on_target( t );
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1259060 equip driver
// 1244243 rppm driver
// 1259061 buff
void blessed_pango_charm( special_effect_t& effect )
{
  auto stat_amount = effect.driver()->effectN( 1 ).average( effect );
  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1259061 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, stat_amount );

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  effect.spell_id    = effect.trigger()->id();
  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1244276 driver
// 1259124 rppm driver
// 1259127 heal coeff?
// 1259128 damage
// 1259130 heal
void primal_spore_binding( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Primal Spore Binding: What determines if you get a damage proc vs healing proc is unknown." );

  auto damage_amount = effect.driver()->effectN( 1 ).average( effect );
  auto heal_amount   = effect.driver()->effectN( 2 ).average( effect );

  auto damage = create_proc_action<generic_aoe_proc_t>( "primal_spore_explosion", effect, 1259128 );
  damage->base_dd_min += damage_amount;
  damage->base_dd_max += damage_amount;

  auto heal =
    create_proc_action<base_generic_aoe_proc_t<proc_heal_t>>( "primal_spore_explosion_heal", effect, 1259130 );
  heal->base_dd_min += heal_amount;
  heal->base_dd_max += heal_amount;
  heal->name_str_reporting = "Heal";

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  damage->base_multiplier *= role_mult( effect );
  heal->base_multiplier *= role_mult( effect );

  effect.spell_id = effect.trigger()->id();

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ damage, heal ]( auto, auto, player_t* t, auto ) {
      if ( t->is_enemy() )
        damage->execute_on_target( t );
      else
        heal->execute_on_target( t );
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1251906 driver
// 1252383 rppm driver
// 1252389 dot
void prismatic_focusing_iris( special_effect_t& effect )
{
  auto dot_damage = effect.driver()->effectN( 1 ).average( effect );

  auto dot =
    create_proc_action<generic_proc_t>( "prismatic_focusing_iris", effect, effect.trigger()->effectN( 1 ).trigger() );
  dot->base_td += dot_damage;

  // skip setup if callback has been created by already having another copy of the enchant
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  auto pct_per_gem  = effect.driver()->effectN( 3 ).percent();
  dot->base_td_multiplier *= 1.0 + ( pct_per_gem * unique_gem_list( effect.player, gem_colors ).size() );

  dot->base_td_multiplier *= role_mult( effect );
  dot->base_td_multiplier *= bandolier_mul( effect.player );

  effect.spell_id       = effect.trigger()->id();
  effect.execute_action = dot;

  new dbc_proc_callback_t( effect.player, effect );
}

// Thalassian Phoenix Torque
// 1251815 Driver
// 1251907 Damage
// 1251908 Heal
void thalassian_phoenix_torque( special_effect_t& effect )
{
  auto pct_per_gem = effect.driver()->effectN( 2 ).percent();

  auto damage         = create_proc_action<generic_proc_t>( "phoenix_flames", effect, 1251907 );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= 1.0 + ( pct_per_gem * unique_gem_list( effect.player, gem_colors ).size() );
  damage->base_multiplier *= role_mult( effect );
  damage->base_multiplier *= bandolier_mul( effect.player );

  auto heal = create_proc_action<generic_heal_t>( "phoenix_flames_heal", effect, 1251908 );
  heal->name_str_reporting = "Heal";
  heal->base_dd_min = heal->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
  heal->base_multiplier *= 1.0 + ( pct_per_gem * unique_gem_list( effect.player, gem_colors ).size() );
  heal->base_multiplier *= role_mult( effect );
  heal->base_multiplier *= bandolier_mul( effect.player );

  effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ damage, heal ]( auto, auto, player_t* t, auto ) {
        if ( t->is_enemy() )
          damage->execute_on_target( t );
        else
          heal->execute_on_target( t );
      } );

  new dbc_proc_callback_t( effect.player, effect );
}

// Signet of Azerothian Blessings
// 1251902 Driver
// 1252202 Buff
void signet_of_azerothian_blessings( special_effect_t& effect )
{
  auto base_value = effect.driver()->effectN( 1 ).average( effect );
  std::unordered_map<stat_e, double> values    = { { STAT_HASTE_RATING, 1.0 },
                                                   { STAT_CRIT_RATING, 1.0 },
                                                   { STAT_MASTERY_RATING, 1.0 },
                                                   { STAT_VERSATILITY_RATING, 1.0 } };

  std::unordered_map<stat_e, gem_color_e> gems = { { STAT_HASTE_RATING, GEM_PERIDOT },
                                                   { STAT_CRIT_RATING, GEM_GARNET },
                                                   { STAT_MASTERY_RATING, GEM_AMETHYST },
                                                   { STAT_VERSATILITY_RATING, GEM_LAPIS } };

  auto buff = create_buff<stat_buff_t>( effect.player, effect.driver()->effectN( 1 ).trigger() );

  for ( auto stat : secondary_ratings )
  {
    int count = 0;
    for( auto gem : equipped_gem_list( effect.player, gem_colors ) )
      if ( gem == gems.at( stat ) )
        count++;

    values.at( stat ) =
        base_value * ( 1.0 + count * effect.driver()->effectN( 2 ).percent() ) * bandolier_mul( effect.player );

    buff->add_stat( stat, values.at( stat ) );
  }

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// Loa Worshiper's Band
// 1251904 Driver
// 1252524 Capybara Buff - Always Available
// 1257183 Nalorakk Buff - Garnet
// 1252832 Nalorakk Periodic Trigger - Garnet
// 1252814 Halazzi Damage - Amethyst
// 1252817 Janalai Damage - Lapis
// 1252818 Akilzon Buff - Peridot
// TODO: Does bandolier do anything special for this?
void loa_worshipers_band( special_effect_t& effect )
{
  enum loa_e : unsigned
  {
    LOA_CAPYBARA,
    LOA_NALORAKK,
    LOA_HALAZZI,
    LOA_JANALAI,
    LOA_AKILZON,
    LOA_MAX
  };

  struct loa_worshipers_band_cb_t final : public dbc_proc_callback_t
  {
    buff_t* capybara;
    buff_t* nalorakk;
    action_t* halazzi;
    action_t* janalai;
    buff_t* akilzon;

    std::vector<loa_e> loas;

    loa_worshipers_band_cb_t( const special_effect_t& e )
      : dbc_proc_callback_t( e.player, e ),
        capybara( nullptr ),
        nalorakk( nullptr ),
        halazzi( nullptr ),
        janalai( nullptr ),
        akilzon( nullptr )
    {
      // Capybara is always available, even with no gems socketed.
      loas.push_back( LOA_CAPYBARA );
      double capy_value = effect.driver()->effectN( 2 ).average( effect );
      capy_value *= bandolier_mul( effect.player );

      capybara = create_buff<stat_buff_t>( e.player, e.player->find_spell( 1252524 ) )
        ->add_stat_from_effect_type( A_MOD_STAT, capy_value );

      if ( range::contains( unique_gem_list( e.player, gem_colors ), GEM_GARNET ) )
      {
        loas.push_back( LOA_NALORAKK );
        auto periodic_spell = e.player->find_spell( 1252832 );
        auto nalorakk_spell = periodic_spell->effectN( 1 ).trigger();
        double nalo_value = nalorakk_spell->effectN( 1 ).average( e );
        nalo_value *= bandolier_mul( effect.player );

        auto nalorakk_stat = create_buff<stat_buff_t>( e.player, "nalorakks_call_to_war_crit", nalorakk_spell )
          ->set_stat_from_effect_type( A_MOD_RATING, nalo_value )
          ->set_name_reporting( "Crit" );

        nalorakk = create_buff<buff_t>( e.player, periodic_spell )
          ->set_tick_callback( [ nalorakk_stat ]( buff_t*, int, timespan_t ) {
            nalorakk_stat->trigger();
          } );
      }

      if ( range::contains( unique_gem_list( e.player, gem_colors ), GEM_AMETHYST ) )
      {
        loas.push_back( LOA_HALAZZI );
        double halazzi_value = effect.driver()->effectN( 3 ).average( effect );
        halazzi_value *= bandolier_mul( effect.player );

        halazzi = create_proc_action<generic_proc_t>( "claws_of_halazzi", e, 1252814 );
        halazzi->base_dd_min = halazzi->base_dd_max = halazzi_value;
        // halazzi->base_multiplier *= role_mult( e.player ); - Role Mult currently not applied to Claws of Halazzi
      }

      if ( range::contains( unique_gem_list( e.player, gem_colors ), GEM_LAPIS ) )
      {
        loas.push_back( LOA_JANALAI );
        double janalai_value = effect.driver()->effectN( 4 ).average( effect );
        janalai_value *= bandolier_mul( effect.player );

        janalai = create_proc_action<generic_aoe_proc_t>( "janalais_flames", e, 1252817, true );
        janalai->base_dd_min = janalai->base_dd_max = janalai_value;
        janalai->base_multiplier *= role_mult( e.player );
      }

      if ( range::contains( unique_gem_list( e.player, gem_colors ), GEM_PERIDOT ) )
      {
        loas.push_back( LOA_AKILZON );
        const spell_data_t* akilzon_spell = e.player->find_spell( 1252818 );
        double akilzon_value = akilzon_spell->effectN( 1 ).average( e );
        akilzon_value *= bandolier_mul( effect.player );

        // Akilzon buff has the values in the buff itself.
        akilzon = create_buff<stat_buff_t>( e.player, akilzon_spell )
          ->add_stat_from_effect( 1, akilzon_value );
      }
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      auto loa = rng().range( loas );
      switch (loa)
      {
        case LOA_CAPYBARA:
          capybara->trigger();
          break;
        case LOA_NALORAKK:
          nalorakk->trigger();
          break;
        case LOA_HALAZZI:
          halazzi->execute_on_target( t );
          break;
        case LOA_JANALAI:
          janalai->execute_on_target( t );
          break;
        case LOA_AKILZON:
          akilzon->trigger();
          break;
        default:
          break;
      }
    }
  };

  new loa_worshipers_band_cb_t( effect );
}

// 1261968 driver
// 1262512 rppm
// 1262515 damage
// 1262513 heal
void b0p_curator_of_booms( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "B0P Curator of Booms: Implemented assuming procs on enemies will only fire damaging bombs, "
    "and procs on allies will only fire healing bombs. Each proc will randomly do 20%-100% of maximum amount. "
    "This has not be verified in-game." );

  auto damage_eff = effect.driver()->effectN( 2 );
  auto heal_eff = effect.driver()->effectN( 3 );

  auto max_bombs = as<int>( effect.driver()->effectN( 1 ).base_value() );

  auto damage = create_proc_action<generic_proc_t>( "big_boom", effect, damage_eff.trigger() );
  damage->base_dd_min += damage_eff.average( effect );
  damage->base_dd_max += damage_eff.average( effect );

  auto heal = create_proc_action<generic_heal_t>( "big_boom_heal", effect, heal_eff.trigger() );
  heal->name_str_reporting = "Heal";
  heal->base_dd_min += heal_eff.average( effect );
  heal->base_dd_max += heal_eff.average( effect );

  // skip setup if callback has been created by already having another copy of the embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  effect.spell_id = effect.trigger()->id();

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ damage, heal, max_bombs ]( const dbc_proc_callback_t* cb, auto, player_t* t, auto ) {
      auto _bombs = cb->rng().range( max_bombs ) + 1;
      auto _mul = as<double>( _bombs ) / max_bombs;

      cb->listener->sim->print_debug( "{} launching {} BIG BOMBS", *cb->listener, _bombs );

      if ( t->is_enemy() )
      {
        auto orig_mul = damage->base_multiplier;
        damage->base_multiplier *= _mul;
        damage->execute_on_target( t );
        damage->base_multiplier = orig_mul;
      }
      else
      {
        auto orig_mul = heal->base_multiplier;
        heal->base_multiplier *= _mul;
        heal->execute_on_target( t );
        heal->base_multiplier = orig_mul;
      }
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1246309 on-use
// 1279407 damage
void b1p_scorcher_of_souls( special_effect_t& effect )
{
  struct b1p_scorcher_of_souls_t : public generic_proc_t
  {
    b1p_scorcher_of_souls_t( const special_effect_t& e ) : generic_proc_t( e, "b1p_scorcher_of_souls", e.driver() )
    {
      // no split or increase # target so use generic_proc_t with aoe = -1
      tick_action = create_proc_action<generic_proc_t>( "b1p_scorcher_of_souls_tick", e, e.trigger() );
      tick_action->aoe = -1;
    }

    void execute() override
    {
      // this might blow up, in which case we'll need to figure out another workaround
      start_gcd();

      generic_proc_t::execute();
    }
  };

  effect.execute_action = create_proc_action<b1p_scorcher_of_souls_t>( "b1p_scorcher_of_souls", effect );
}

// 1296982 Driver
// 1301037 RPPM
// 1301039 Buff
// 1301049 Damage
void polished_ammolite( special_effect_t& effect )
{
  effect.player->sim->error(
      UNVERIFIED_IMPLEMENTATION,
      "Polished Ammolite: Implementation currently assumes that the stat effect cannot trigger while at five stacks. "
      "This has not be verified in-game." );

  auto damage = create_proc_action<generic_proc_t>( "ammolitic_burst", effect, 1301049 );
  damage->base_dd_min += effect.driver()->effectN( 2 ).average( effect );
  damage->base_dd_max += effect.driver()->effectN( 2 ).average( effect );

  auto stat_amount = effect.driver()->effectN( 1 ).average( effect );
  auto buff        = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1301039 ) )
                         ->add_stat_from_effect_type( A_MOD_RATING, stat_amount * bandolier_mul( effect.player ) );

  // skip setup if callback has been created by already having another copy of the embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  damage->base_multiplier *= role_mult( effect );
  damage->base_multiplier *= bandolier_mul( effect.player );
  damage->base_crit = 1.0;

  struct polished_ammolite_cb_t final : public dbc_proc_callback_t
  {
    buff_t* buff;
    action_t* damage;

    polished_ammolite_cb_t( const special_effect_t& e, buff_t* triggered_buff, action_t* triggered_damage )
      : dbc_proc_callback_t( e.player, e ), buff( triggered_buff ), damage( triggered_damage )
    {
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      if ( buff->at_max_stacks() )
      {
        damage->execute_on_target( t );
      }
      else
      {
        // Currently assumed this cannot re-trigger while at maximum stacks.
        buff->trigger();
      }
    }
  };

  effect.spell_id     = effect.trigger()->id();
  effect.proc_flags2_ = PF2_CRIT;

  new polished_ammolite_cb_t( effect, buff, damage );
}

// Driver 1296550. Effect 1 => DoT Effect 2 => Explosion.
// 1296561 RPPM
// 1296565 DoT
// 1296567 Explosion
void snakeskin_lining( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
                             "Snakeskin Lining: The chance for the Explosion Damage is unknown. The tick size is "
                             "unknown. Currently unknown if the Explosion is true split or has scaling." );

  auto corrosive_venom_dot = effect.trigger()->effectN( 1 ).trigger();
  auto dot_td              = effect.driver()->effectN( 1 ).average( effect );
  auto explosive_dd        = effect.driver()->effectN( 2 ).average( effect );


  // TODO: Is this per tick? Spell Data shows both.
  // dot_td *= corrosive_venom_dot->effectN( 1 ).period() / corrosive_venom_dot->duration();

  assert( corrosive_venom_dot->effectN( 1 ).subtype() == A_PERIODIC_DAMAGE );

  auto dot_damage = create_proc_action<generic_proc_t>( "corrosive_venom", effect, corrosive_venom_dot );
  dot_damage->base_td += dot_td;

  // TODO: Confirm if this has meteor scaling or is fully split
  auto aoe_damage = create_proc_action<generic_aoe_proc_t>( "toxic_eruption", effect, 1296567 );
  aoe_damage->base_dd_min += explosive_dd;
  aoe_damage->base_dd_max += explosive_dd;

  // skip setup if callback has been created by already having another copy of the Embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  dot_damage->base_multiplier *= role_mult( effect );
  aoe_damage->base_multiplier *= role_mult( effect );

  dot_damage->add_child( aoe_damage );

  struct snakeskin_lining_cb_t final : public dbc_proc_callback_t
  {
    action_t* dot_action;
    action_t* explosion_action;

    snakeskin_lining_cb_t( const special_effect_t& e, action_t* dot, action_t* explosion )
      : dbc_proc_callback_t( e.player, e ), dot_action( dot ), explosion_action( explosion )
    {
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* s ) override
    {
      if ( s )
      {
        if ( dot_action->get_dot( get_target( t, s ) )->is_ticking() )
        {
          // TODO: The chance for the Explosion Damage is unknown. This is a placeholder. Please update this.
          // Currently assuming that it always triggers if it is currently up and does not refresh.
          explosion_action->set_target( get_target( t, s ) );
          auto proc_state    = explosion_action->get_state();
          proc_state->target = explosion_action->target;
          explosion_action->snapshot_state( proc_state, explosion_action->amount_type( proc_state ) );
          explosion_action->schedule_execute( proc_state );
        }
        else
        {
          dot_action->set_target( get_target( t, s ) );
          auto proc_state    = dot_action->get_state();
          proc_state->target = dot_action->target;
          dot_action->snapshot_state( proc_state, dot_action->amount_type( proc_state ) );
          dot_action->schedule_execute( proc_state );
        }
      }
    }
  };

  effect.spell_id = effect.trigger()->id();

  new snakeskin_lining_cb_t( effect, dot_damage, aoe_damage );
}

// 1296870 Driver
// 1296881 RPPM
// 1296884 Buff
void adorned_fang( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
                             "Adorned Fang: The increased proc chance for low health enemies is currently unknown. A "
                             "placeholder value has been used instead." );

  auto stat_amount = effect.driver()->effectN( 1 ).average( effect );
  auto buff        = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1296884 ) )
                         ->add_stat_from_effect_type( A_MOD_RATING, stat_amount );

  // skip setup if callback has been created by already having another copy of the Embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  effect.spell_id    = effect.trigger()->id();
  effect.custom_buff = buff;

  struct adorned_fang_cb_t final : public dbc_proc_callback_t
  {
    double base_ppm;

    adorned_fang_cb_t( const special_effect_t& e )
      : dbc_proc_callback_t( e.player, e ), base_ppm( e.trigger()->real_ppm() )
    {
    }

    void trigger( const proc_data_t& source_data, player_t* target, action_state_t* state,
                  proc_trigger_type_e type ) override
    {
      // TODO: The amount the proc chance is increased for each missing health is currently unknown. This is a
      // placeholder. Please update this.

      static const double increase_for_missing_health = 1.0;
      rppm->set_frequency( base_ppm * ( 1.0 + increase_for_missing_health -
                                        increase_for_missing_health * target->resources.pct( RESOURCE_HEALTH ) ) );

      dbc_proc_callback_t::trigger( source_data, target, state, type );
    }
  };

  new adorned_fang_cb_t( effect );
}

// 1297382 Driver
// 1295897 RPPM
// 1295898 1295899 1295900 1295901 Buffs
void hunters_ritual_stone( special_effect_t& effect )
{
  std::array<buff_t*, 4> buffs = { nullptr, nullptr, nullptr, nullptr };

  auto stat_amount = effect.driver()->effectN( 2 ).average( effect );

  int _idx = 0;
  for ( auto id : { 1295898, 1295899, 1295900, 1295901 } )
  {
    buffs[ _idx ] = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( id ) )
                        ->add_stat_from_effect_type( A_MOD_RATING, stat_amount );
    _idx++;
  }

  for ( auto b : buffs )
  {
    if ( !b )
      throw std::runtime_error( "Failed to create buff for Hunters Ritual Stone" );
  }

  // skip setup if callback has been created by already having another copy of the Embellishment
  if ( find_special_effect( effect.player, effect.trigger()->id() ) )
    return;

  struct hunters_ritual_stone_cb_t final : public dbc_proc_callback_t
  {
    std::array<buff_t*, 4> buffs;

    hunters_ritual_stone_cb_t( const special_effect_t& e, std::array<buff_t*, 4> b )
      : dbc_proc_callback_t( e.player, e ), buffs( b )
    {
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      rng().range( buffs )->trigger();
    }
  };

  effect.spell_id = effect.trigger()->id();
  new hunters_ritual_stone_cb_t( effect, buffs );
}
}  // namespace embellishments

namespace darkmoon
{
// Blood
// 1245053 Embellishment Driver
// 1245001 Trinket Driver
// 1245012 RPPM
// 1245025 Stat Buff
// TODO: What happens with both the trinket, and embellishment active?
void blood( special_effect_t& effect )
{
  // skip setup if callback has been created by already having trinket or embellishment
  bool do_setup = find_special_effect( effect.player, effect.trigger()->id() ) == nullptr;

  std::unordered_map<stat_e, buff_t*> buffs;

  create_all_stat_buffs( effect, effect.player->find_spell( 1245025 ), effect.driver()->effectN( 1 ).average( effect ),
    [ &buffs ]( stat_e s, buff_t* b ) { buffs[ s ] = b; }, do_setup );

  struct blood_cb_t : public dbc_proc_callback_t
  {
    std::unordered_map<stat_e, buff_t*> buffs;

    blood_cb_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> map )
      : dbc_proc_callback_t( e.player, e ), buffs( std::move( map ) )
    {}

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      auto stat = util::find_stat( listener, secondary_ratings, std::less_equal() );
      for ( auto [ s, b ] : buffs )
      {
        if ( stat == s )
          b->trigger();
        else
          b->expire();
      }
    }
  };

  if ( do_setup )
  {
    effect.spell_id = effect.trigger()->id();

    new blood_cb_t( effect, buffs );
  }
}

// Rot
// 1245055 Embellishment Driver
// 1245051 Trinket Driver
// 1244332 RPPM
// 1247411 Asyncronous DoT
// TODO: What happens with both the trinket, and embellishment active?
void rot( special_effect_t& effect )
{
  // skip setup if callback has been created by already having trinket or embellishment
  bool do_setup = find_special_effect( effect.player, effect.trigger()->id() ) == nullptr;

  struct root_rot_t : public generic_proc_t
  {
    root_rot_t( const special_effect_t& e ) : generic_proc_t( e, "root_rot", e.trigger()->effectN( 1 ).trigger() )
    {
      dot_max_stack = 1;  // Override Max Stacks to 1, this behavior is handled by the asyncronous debuff
    }

    double composite_ta_multiplier( const action_state_t* s ) const override
    {
      double m = generic_proc_t::composite_ta_multiplier( s );

      if ( auto debuff = find_debuff( s->target ) )
        m *= debuff->check();
      else
        m = 0.0;

      return m;
    }

    buff_t* create_debuff( player_t* t ) override
    {
      return make_buff<buff_t>( actor_pair_t( t, player ), "root_rot_debuff", &data() )
        ->set_activated( true )
        ->set_duration( data().duration() + 1_ms );  // Extra 1ms to avoid expiration before next tick
    }

    void execute() override
    {
      generic_proc_t::execute();
      get_debuff( execute_state->target )->trigger();
    }
  };

  auto dot = create_proc_action<root_rot_t>( "root_rot", effect );
  dot->base_td += effect.driver()->effectN( 1 ).average( effect );

  if ( do_setup )
  {
    effect.spell_id = effect.trigger()->id();
    effect.execute_action = dot;

    new dbc_proc_callback_t( effect.player, effect );
  }
}

// Void
// 1245052 Embellishment Driver
// 1244254 Trinket Driver
// 1244253 RPPM
// 1244617 Asyncronous Buff
void void_( special_effect_t& effect )
{
  // skip setup if callback has been created by already having trinket or embellishment
  bool do_setup = find_special_effect( effect.player, effect.trigger()->id() ) == nullptr;

  auto buff = create_buff<stat_buff_t>( effect.player, effect.trigger()->effectN( 1 ).trigger() )
    ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );

  if ( do_setup )
  {
    effect.custom_buff = buff;
    effect.spell_id = effect.trigger()->id();

    new dbc_proc_callback_t( effect.player, effect );
  }
}

// Hunt
// 1245054 Embellishment Driver
// 1245050 Trinket Driver
// 1252457 RPPM
// 1252486 Haste Buff - Elemental, Aberration, Demon
// 1252487 Crit Buff - Beast, Mechanical
// 1252488 Mastery Buff - Humanoid, Dragonkin
// 1252489 Versatility Buff - Undead, Giant, Not Specified
// TODO: What happens with both the trinket, and embellishment active?
void hunt( special_effect_t& effect )
{
  // skip setup if callback has been created by already having trinket or embellishment
  bool do_setup = find_special_effect( effect.player, effect.trigger()->id() ) == nullptr;

  std::unordered_map<stat_e, buff_t*> buffs;

  for ( auto id : { 1252486, 1252487, 1252488, 1252489 } )
  {
    auto spell = effect.player->find_spell( id );
    auto buff = create_buff<stat_buff_t>( effect.player, spell )
      ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );

    buffs[ buff->stats.front().stat ] = buff;
  }

  static constexpr std::array<race_e, 9> raid_races_12_0 = { RACE_ABERRATION, RACE_ABERRATION, RACE_HUMANOID,
                                                             RACE_DRAGONKIN,  RACE_HUMANOID,   RACE_HUMANOID,
                                                             RACE_ABERRATION, RACE_ELEMENTAL,  RACE_NOT_SPECIFIED };

  static constexpr std::array<race_e, 8> raid_races_12_1 = { RACE_HUMANOID, RACE_HUMANOID, RACE_MECHANICAL,
                                                             RACE_HUMANOID, RACE_BEAST,    RACE_HUMANOID,
                                                             RACE_HUMANOID, RACE_BEAST };

  static constexpr std::array<race_e, 10> valid_races = {
      RACE_ABERRATION, RACE_BEAST,    RACE_DEMON,      RACE_DRAGONKIN, RACE_ELEMENTAL,
      RACE_GIANT,      RACE_HUMANOID, RACE_MECHANICAL, RACE_UNDEAD,    RACE_NOT_SPECIFIED };

  struct hunt_cb_t : public dbc_proc_callback_t
  {
    enum mode_e
    {
      MODE_SPECIFIED,
      MODE_ACTUAL,
      MODE_RANDOM,
      MODE_RAID_RANDOM
    };

    std::unordered_map<stat_e, buff_t*> buffs;
    race_e race;
    mode_e mode;

    hunt_cb_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> map )
      : dbc_proc_callback_t( e.player, e ), buffs( map ), race( RACE_NONE ), mode( MODE_RAID_RANDOM )
    {
      if ( util::str_compare_ci( e.player->midnight_opts.darkmoon_hunt_race, "none" ) ||
           ( listener->sim->fight_style == fight_style_e::FIGHT_STYLE_DUNGEON_ROUTE &&
             e.player->midnight_opts.darkmoon_hunt_race.is_default() ) )
      {
        mode = MODE_ACTUAL;
      }
      else if ( util::str_compare_ci( e.player->midnight_opts.darkmoon_hunt_race, "random" ) )
      {
        mode = MODE_RANDOM;
      }
      else if ( util::str_compare_ci( e.player->midnight_opts.darkmoon_hunt_race, "raid_random" ) )
      {
        mode = MODE_RAID_RANDOM;
      }
      else
      {
        mode = MODE_SPECIFIED;
        race = util::parse_race_type( e.player->midnight_opts.darkmoon_hunt_race );

        if ( !range::contains( valid_races, race ) )
        {
          std::vector<std::string> valid_strings;
          for ( auto r : valid_races )
          {
            std::string val = util::race_type_string( r );
            valid_strings.emplace_back( val );
          }

          e.player->sim->error( error_level_e::SEVERE,
                                "midnight.darkmoon_hunt_race has invalid race type '{}'. Valid race types are {}. "
                                "Defaulting to targets actual race.",
                                listener->midnight_opts.darkmoon_hunt_race, fmt::join( valid_strings, ", " ) );

          mode = MODE_ACTUAL;
        }
      }
    }

    void pick_random_race()
    {
      race = rng().range( valid_races );
    }

    void pick_random_raid_race()
    {
      if ( listener->sim->dbc->wowv() >= "12.1.0" )
        race = rng().range( raid_races_12_1 );
      else
        race = rng().range( raid_races_12_0 );
    }

    void reset() override
    {
      dbc_proc_callback_t::reset();
      // Pick a new random race each iteration
      if ( mode == MODE_RANDOM )
        pick_random_race();
      else if ( mode == MODE_RAID_RANDOM )
        pick_random_raid_race();
    }

    void trigger_race_buff( race_e r )
    {
      switch ( r )
      {
        case RACE_HUMANOID:
        case RACE_DRAGONKIN:
          buffs[ STAT_MASTERY_RATING ]->trigger();
          break;
        case RACE_ABERRATION:
        case RACE_ELEMENTAL:
        case RACE_DEMON:
          buffs[ STAT_HASTE_RATING ]->trigger();
          break;
        case RACE_BEAST:
        case RACE_MECHANICAL:
          buffs[ STAT_CRIT_RATING ]->trigger();
          break;
        case RACE_GIANT:
        case RACE_UNDEAD:
        case RACE_NOT_SPECIFIED:
          buffs[ STAT_VERSATILITY_RATING ]->trigger();
          break;
        default:
          break;
      }
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      if ( mode == MODE_ACTUAL )
        trigger_race_buff( t->race );
      else
        trigger_race_buff( race );
    }
  };

  if ( do_setup )
  {
    effect.spell_id = effect.trigger()->id();

    new hunt_cb_t( effect, std::move( buffs ) );
  }
}
}  // namespace darkmoon

namespace trinkets
{
// Heart of the Wind
// 1250599 Driver
// 1263318 Buff
void heart_of_the_wind( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, effect.trigger() )
                  ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// Kroluk's Warbanner
// 1250563 driver
// 1255816 damage
void kroluks_warbanner( special_effect_t& effect )
{
  auto damage = create_proc_action<generic_proc_t>( "kroluks_warbanner", effect, 1255816 );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  effect.execute_action = damage;

  new dbc_proc_callback_t( effect.player, effect );
}

// Vessel of Souls
// 1250602 Driver
// 1265513 Area Trigger
// 1265566 Buff
void vessel_of_souls( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1265566 ) )
                ->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) );

  // create the fake tracker buff to track orb spawns
  auto orb = create_buff<buff_t>( effect.player, "a_restless_soul_orb", effect.trigger() )
    ->set_quiet( true )
    ->set_stack_behavior( buff_stack_behavior::ASYNCHRONOUS )
    ->set_max_stack( 15 )  // sufficiently high??
    ->set_chance( 1.0 - effect.player->midnight_opts.vessel_of_tortured_souls_miss_chance );

  effect.custom_buff = orb;

  new dbc_proc_callback_t( effect.player, effect );

  // create a fake callback to proc on next ability that can be cast while moving
  auto pickup = new special_effect_t( effect.player );
  pickup->name_str = "a_restless_soul_pickup";
  pickup->spell_id = orb->data().id();
  pickup->proc_flags_ = PF_CAST_SUCCESSFUL;
  pickup->proc_chance_ = 1.0;
  pickup->set_can_only_proc_from_class_abilities( true );
  pickup->set_can_proc_from_procs( false );
  effect.player->special_effects.push_back( pickup );

  struct a_restless_soul_pickup_cb_t : public dbc_proc_callback_t
  {
    buff_t* buff;
    buff_t* orb;

    a_restless_soul_pickup_cb_t( const special_effect_t& e, buff_t* buff, buff_t* orb )
      : dbc_proc_callback_t( e.player, e ), buff( buff ), orb( orb )
    {}

    void trigger( const proc_data_t& data, player_t* t, action_state_t* s, proc_trigger_type_e type ) override
    {
      // trigger only if the action is usable while moving
      // we can't just use usable_moving() since it returns false for melee abilities
      if ( ( s->action->trigger_gcd > 0_ms && s->action->execute_time() == 0_ms ) ||
           ( s->action->channeled && s->action->usable_moving() ) )
      {
        dbc_proc_callback_t::trigger( data, t, s, type );
      }
    }

    void execute( const spell_data_t*, player_t*, action_state_t* s ) override
    {
      if ( auto move_delay = s->action->gcd() - 10_ms; orb->remains_gt( move_delay ) )
      {
        make_event( *s->action->sim, move_delay, [ this ] {
          buff->trigger();
          orb->decrement();
        } );
      }
    }
  };

  auto cb = new a_restless_soul_pickup_cb_t( *pickup, buff, orb );
  cb->activate_with_buff( orb );
}

// Mark of Light
// 1250582 Driver
// 1258226 Damage
void mark_of_light( special_effect_t& effect )
{
  auto damage = create_proc_action<generic_aoe_proc_t>( "mark_of_light", effect, 1258226 );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  effect.execute_action = damage;

  new dbc_proc_callback_t( effect.player, effect );
}

// Solarflare Prism
// 1254640 Driver
// 1255504 Buff
void solarflare_prism( special_effect_t& effect )
{
  struct solarflare_prism_buff_t : public stat_buff_t
  {
    double hp_inc;
    double max_val;

    solarflare_prism_buff_t( std::string_view n, const special_effect_t& e )
      : stat_buff_t( e.player, n, e.player->find_spell( 1255504 ) ),
        hp_inc( e.driver()->effectN( 2 ).average( e ) ),
        max_val( e.driver()->effectN( 4 ).average( e ) )
    {
      add_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 1 ).average( e ) );
    }

    double buff_stat_stack_amount( const buff_stat_t& stat, int ) const override
    {
      return std::min( stat.amount + hp_inc * check_value(), max_val );
    }
  };

  struct solarflare_prism_cb_t final : public dbc_proc_callback_t
  {
    buff_t* buff;

    solarflare_prism_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {
      buff = make_buff<solarflare_prism_buff_t>( "solarflare_prism", e );
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      buff->trigger( -1, 100.0 - t->health_percentage() );
    }
  };

  new solarflare_prism_cb_t( effect );
}

// Sapling of the Dawnroot
// 1250604 Driver
// 1263077 Pet Summon
// 1263087 Pet Aura (Overrides Auto Attack)
// 1263101 Auto Attack
// 1263121 Demise Explosion
void sapling_of_the_dawnroot( special_effect_t& effect )
{
  struct lightbloom_lashing_t final : public attack_t
  {
    lightbloom_lashing_t( pet_t* p, const special_effect_t& e, std::string_view name, action_t* a = nullptr )
      : attack_t( name, p, e.player->find_spell( 1263101 ) )
    {
      auto proxy = a;
      auto it    = range::find( proxy->child_action, data().id(), &action_t::id );
      if ( it != proxy->child_action.end() )
        stats = ( *it )->stats;
      else
        proxy->add_child( this );

      background = repeating = not_a_proc = may_crit = true;
      special                                        = false;
      trigger_gcd                                    = 0_ms;
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );
    }
  };

  struct sappy_demise_t final : public spell_t
  {
    sappy_demise_t( const special_effect_t& e, std::string_view n, pet_t* p, const spell_data_t* s, action_t* a )
      : spell_t( n, p, s )
    {
      auto proxy = a;
      auto it    = range::find( proxy->child_action, data().id(), &action_t::id );
      if ( it != proxy->child_action.end() )
        stats = ( *it )->stats;
      else
        proxy->add_child( this );

      background = split_aoe_damage = true;
      aoe                           = -1;
      base_dd_min = base_dd_max = e.driver()->effectN( 2 ).average( e );
      base_multiplier *= role_mult( e );
    }
  };

  struct uprooted_lasher_pet_t final : public unique_gear_pet_t
  {
    const special_effect_t& effect;

    uprooted_lasher_pet_t( const special_effect_t& e, action_t* parent = nullptr )
      : unique_gear_pet_t( "uprooted_lasher", e, &parent->data() ), effect( e )
    {
      parent_action = parent;
      main_hand_weapon.type = WEAPON_BEAST;
      main_hand_weapon.swing_time = 1500_ms;
      use_auto_attack = true;
    }

    void demise() override
    {
      // Dont explode if the sim has ended.
      if( !sim->event_mgr.canceled )
        sappy_demise->execute();
      unique_gear_pet_t::demise();
    }

    attack_t* create_auto_attack() override
    {
      return new lightbloom_lashing_t( this, effect, "lightbloom_lashing", parent_action );
    }

    void create_actions() override
    {
      unique_gear_pet_t::create_actions();
      sappy_demise = new sappy_demise_t( effect, "sappy_demise", this, find_spell( 1263121 ), parent_action );
    }

    double composite_melee_auto_attack_speed() const override
    {
      return 1.0;
    }

  private:
    action_t* sappy_demise;
  };

  struct sapling_of_the_dawnroot_t final : public generic_proc_t
  {
    spawner::pet_spawner_t<uprooted_lasher_pet_t> lasher;

    sapling_of_the_dawnroot_t( const special_effect_t& e )
      : generic_proc_t( e, "sapling_of_the_dawnroot", e.driver() ), lasher( "uprooted_lasher", e.player )
    {
      auto lasher_summon_spell = e.player->find_spell( 1263077 );
      lasher.set_creation_callback( [ &e, this ]( player_t* ) { return new uprooted_lasher_pet_t( e, this ); } );
      lasher.set_default_duration( lasher_summon_spell->duration() );
    }

    void execute() override
    {
      generic_proc_t::execute();
      lasher.spawn();
    }
  };

  effect.execute_action = create_proc_action<sapling_of_the_dawnroot_t>( "sapling_of_the_dawnroot", effect );

  new dbc_proc_callback_t( effect.player, effect );
}

// Seed of the Devouring Wild
// 1250580 Driver
// 1259351 Values
// 1259352 Buff
void seed_of_the_devouring_wild( special_effect_t& effect )
{
  auto equip = find_special_effect( effect.player, 1259351 );
  assert( equip && "Seed of the Devouring Wild missing equip effect" );

  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1259352 ) )
                ->set_stat_from_effect_type( A_MOD_RATING, equip->driver()->effectN( 2 ).average( effect ) );

  auto damage         = create_proc_action<generic_aoe_proc_t>( "seed_of_the_devouring_wild", effect, effect.driver() );
  damage->base_dd_min = damage->base_dd_max = equip->driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  effect.execute_action = damage;
  effect.custom_buff    = buff;
}

// Idol of the War Loa
// 1250567 Driver
// 1258222 Ally Speed Buff
// 1258223 Buff
// Speed Buff NYI, TODO: implement if it matters for sims.
void idol_of_the_war_loa( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, effect.trigger() )
                ->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) );

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// Gaze of the Alnseer
// 1256896 Driver
// 1266686 Alnsight Buff
// 1266687 Primary Buff
// 1266701 vfx
void gaze_of_the_alnseer( special_effect_t& effect )
{
  auto alnsight_spell = effect.trigger();
  auto buff = create_buff<buff_t>( effect.player, alnsight_spell );

  auto stat = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1266687 ) )
                  ->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) );

  auto alnsight          = new special_effect_t( effect.player );
  alnsight->item         = effect.item;
  alnsight->spell_id     = alnsight_spell->id();
  alnsight->custom_buff  = stat;
  alnsight->proc_flags2_ = PF2_ALL_HIT;
  effect.player->special_effects.push_back( alnsight );

  struct alnsight_cb_t : public dbc_proc_callback_t
  {
    cooldown_t* orig_cd = nullptr;
    bool refreshed = false;

    alnsight_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {}

    void initialize() override
    {
      dbc_proc_callback_t::initialize();

      orig_cd = cooldown;
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      // when bugged, the next trigger does not obey the icd
      if ( refreshed )
      {
        refreshed = false;
        cooldown = nullptr;
      }
      else if ( !cooldown )
      {
        cooldown = orig_cd;
      }

      proc_buff->trigger();
    }

    void reset() override
    {
      cooldown = orig_cd;
      refreshed = false;
    }
  };

  auto alnsight_cb = new alnsight_cb_t( *alnsight );
  alnsight_cb->activate_with_buff( buff, true );

  effect.name_str = "gaze_of_the_alnseer";  // trigger has it's own cb so explicitly name the driver
  effect.custom_buff = buff;

  struct gaze_of_the_alnseer_cb_t : public dbc_proc_callback_t
  {
    alnsight_cb_t* proc_cb;

    gaze_of_the_alnseer_cb_t( const special_effect_t& e, alnsight_cb_t* cb )
      : dbc_proc_callback_t( e.player, e ), proc_cb( cb )
    {}

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      // if alnsight is refreshed while it's icd is down, bug it out
      // TODO: what happens if it's refreshed again while it's bugged?
      if ( proc_buff->check() && proc_cb->cooldown && proc_cb->cooldown->down() )
      {
        assert( proc_cb->active );
        proc_cb->refreshed = true;
      }

      proc_buff->trigger();
    }
  };

  new gaze_of_the_alnseer_cb_t( effect, alnsight_cb );
}


// Resonant Bellowstone
// 1250564 Driver
// 1254180 Buff
// 1254331 Stacking Buff
void resonant_bellowstone( special_effect_t& effect )
{
  auto last_roar_spell = effect.trigger();
  auto echoing_roar = last_roar_spell->effectN( 2 ).trigger();

  auto buff = create_buff<stat_buff_t>( effect.player, last_roar_spell )
                ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );
  auto stacking_buff = create_buff<stat_buff_t>( effect.player, echoing_roar )
                         ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 2 ).average( effect ) );

  auto last_roar          = new special_effect_t( effect.player );
  last_roar->name_str     = "last_roar_proc";
  last_roar->item         = effect.item;
  last_roar->spell_id     = last_roar_spell->id();
  last_roar->custom_buff  = stacking_buff;
  last_roar->proc_flags2_ = PF2_CRIT;
  effect.player->special_effects.push_back( last_roar );

  auto last_roar_cb = new dbc_proc_callback_t( effect.player, *last_roar );
  last_roar_cb->activate_with_buff( buff, true );

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// Undreamt God's Oozing Vestige
// 1256790 Driver
// 1269597 AoE damage
// 1269591 DoT
void undreamt_gods_oozing_vestige( special_effect_t& effect )
{
  struct undreamt_gods_oozing_vestige_cb_t final : dbc_proc_callback_t
  {
    action_t* dot;
    action_t* aoe;
    undreamt_gods_oozing_vestige_cb_t( special_effect_t& e, action_t* a )
      : dbc_proc_callback_t( e.player, e ), dot( nullptr ), aoe( a )
    {
      dot = create_proc_action<generic_proc_t>( "volatile_phlegm", e, e.trigger() );
      // Data has dot duration as infinite. Setting it to an extremely high value to get periodic behavior
      dot->dot_duration = 900_s;
      dot->base_td = e.driver()->effectN( 1 ).average( e );
      dot->base_td_multiplier *= role_mult( e );
      dot->add_child( aoe );
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      dot->execute_on_target( t );
      dot_t* d = dot->get_dot( t );
      if ( d && d->is_ticking() && d->at_max_stacks() )
      {
        d->cancel();
        aoe->execute();
      }
    }
  };

  auto aoe = create_proc_action<generic_aoe_proc_t>( "phlegmpocalypse", effect, 1269597 );
  aoe->base_dd_min = aoe->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
  aoe->base_multiplier *= role_mult( effect );

  effect.player->register_on_kill_callback( [ aoe, effect ]( player_t* t ) {
    dot_t* d = t->find_dot( "volatile_phlegm", effect.player );
    if ( d && d->is_ticking() && !effect.player->sim->event_mgr.canceled )
      aoe->execute();
  } );

  new undreamt_gods_oozing_vestige_cb_t( effect, aoe );
}

// Light Company Guidon
// 1251817 equip
// 1259633 on use + Haste Buff
// 1262496 Speed Buff
// TODO: Speed buff if it matters for sims.
void light_company_guidon( special_effect_t& effect )
{
  auto equip = find_special_effect( effect.player, 1251817 );
  assert( equip && "Light Company Guidon missing equip effect" );

  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.driver() )
    ->set_stat_from_effect_type( A_MOD_RATING, equip->driver()->effectN( 1 ).average( effect ) )
    ->set_cooldown( 0_ms );
}

// Heart of Ancient Hunger
// 1251822 Driver
// 1262753 Buff
void heart_of_ancient_hunger( special_effect_t& effect )
{
  effect.custom_buff =
      create_buff<stat_buff_t>( effect.player, effect.driver()->effectN( 1 ).trigger() )
          ->set_stat_from_effect_type( A_MOD_RATING,
                                       effect.driver()->effectN( 1 ).average( effect ) /
                                           effect.driver()->effectN( 1 ).trigger()->duration().total_seconds() )
          ->set_reverse( true )
          ->set_max_stack( as<int>( effect.driver()->effectN( 1 ).trigger()->duration().total_seconds() ) );

  new dbc_proc_callback_t( effect.player, effect );
}

// Umbral & Radiant Plume
// 1265809 Umbral Driver
// 1260592 Radiant Driver
// 1265808 Umbral Buff
// 1260615 Radiant Buff
void plume_of_beloren( special_effect_t& effect )
{
  auto buff_spell = effect.driver()->effectN( 1 ).trigger();
  auto buff       = create_buff<stat_buff_t>( effect.player, buff_spell )
                  ->set_stat_from_effect_type(
                      A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) / buff_spell->max_stacks() )
                  ->set_reverse( true )
                  ->set_expire_callback( [ effect ]( buff_t* b, int, timespan_t ) {
                    make_event( *effect.player->sim, 0_ms, [ b ] { b->trigger(); } );
                  } );

  effect.player->register_on_arise_callback( effect.player, [ buff ] { buff->trigger(); } );

  effect.player->register_on_combat_state_callback( [ buff ]( player_t*, bool c ) {
    if ( c )
      buff->set_reverse( true );
    else
      buff->set_reverse( false );
  } );
}

// Sealed Chaos Urn
// 1253115 Buff & Driver
// 1259442 Debuff
// 1259443 Fear
void sealed_chaos_urn( special_effect_t& effect )
{
  auto fear = create_buff<buff_t>( effect.player, "sealed_chaos_urn_fear", effect.player->find_spell( 1259443 ) )
                  ->set_name_reporting( "Fear" )
                  ->set_stack_change_callback( [ effect ]( buff_t*, int, int new_ ) {
                    // Emulate the fear with a stun on the player for the duration of the fear.
                    if ( new_ )
                    {
                      effect.player->buffs.stunned->trigger();
                      effect.player->stun();
                    }
                    else
                    {
                      effect.player->buffs.stunned->expire();
                      if( !effect.player->readying )
                        effect.player->schedule_ready();
                    }
                  } );

  auto debuff = create_buff<buff_t>( effect.player, "sealed_chaos_urn_debuff", effect.driver()->effectN( 2 ).trigger() )
                    ->set_name_reporting( "Debuff" )
                    ->set_expire_callback( [ &effect, fear ]( buff_t*, int, timespan_t d ) {
                      if ( d == 0_ms )
                      {
                        if ( effect.player->midnight_opts.sealed_chaos_urn_dispell )
                        {
                          timespan_t dur = effect.player->rng().gauss_ab(
                              effect.player->midnight_opts.sealed_chaos_urn_dispell_time, 1_s, 500_ms, 4.5_s );
                          fear->trigger( dur );
                        }
                        else
                          fear->trigger();
                      }
                    } );

  effect.player->register_on_kill_callback( [ debuff ]( player_t* ) {
    if ( debuff->check() )
      debuff->expire();
  } );

  effect.custom_buff = create_buff<stat_buff_t>( effect.player, "sealed_chaos_urn_stats", effect.driver(), effect.item )
                         ->set_name_reporting( "Stats" )
                         ->set_stack_change_callback( [ debuff ]( buff_t*, int, int new_ ) {
                           if ( new_ )
                             debuff->trigger();
                         } );
}

// Lost Idol of the Hash'ey
// 1253111 Driver
// 1266182 Primary
// 1266184 Secondary (Highest)
// 1266197 Secondary (Lowest)
void lost_idol_of_the_hashey( special_effect_t& effect )
{
  struct lost_idol_of_the_hashey_cb_t final : public dbc_proc_callback_t
  {
    enum idol_type_e
    {
      NONE,
      PRIMARY,
      HIGHEST,
      LOWEST
    };

    buff_t* primary;
    std::unordered_map<stat_e, buff_t*> highest;
    std::unordered_map<stat_e, buff_t*> lowest;
    std::vector<idol_type_e> idol_types;
    idol_type_e last_type = NONE;

    lost_idol_of_the_hashey_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e ), highest(), lowest()
    {
      primary = create_buff<stat_buff_t>( e.player, e.player->find_spell( 1266182 ) )
        ->set_stat_from_effect_type( A_MOD_STAT, e.driver()->effectN( 2 ).average( e ) );
      deactivate_with_buff( primary );

      create_all_stat_buffs( e, e.player->find_spell( 1266184 ), e.driver()->effectN( 1 ).average( e ),
        [ this ]( stat_e s, buff_t* b ) {
          highest[ s ] = b;
          deactivate_with_buff( b );
        } );

      create_all_stat_buffs( e, e.player->find_spell( 1266197 ), e.driver()->effectN( 1 ).average( e ),
        [ this ]( stat_e s, buff_t* b ) {
          lowest[ s ] = b;
          deactivate_with_buff( b );
        } );
    }

    void reset() override
    {
      dbc_proc_callback_t::reset();

      idol_types = { PRIMARY, HIGHEST, LOWEST };
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      rng().shuffle( idol_types.begin(), idol_types.end() );

      auto type = idol_types.back();

      idol_types.pop_back();  // remove the current type from pool

      if ( last_type != NONE )
        idol_types.push_back( last_type );  // add the previous type back into the pool

      last_type = type;

      switch ( type )
      {
        case PRIMARY: primary->trigger(); break;
        case HIGHEST: highest[ util::highest_stat( listener, secondary_ratings ) ]->trigger(); break;
        case LOWEST:  lowest[ util::lowest_stat( listener, secondary_ratings ) ]->trigger(); break;
        default:                   break;
      }
    }
  };

  new lost_idol_of_the_hashey_cb_t( effect );
}

// Withered Saptor's Paw
// 1253110 Driver
// 1255226 Buff
void withered_saptors_paw( special_effect_t& effect )
{
  size_t stat_idx;

  switch ( effect.player->type )
  {
    case DEATH_KNIGHT:
    case PALADIN:
    case WARRIOR:      stat_idx = 3; break;  // strength
    default:           stat_idx = 1; break;  // agility
  }

  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.trigger() )
    ->set_stat_from_effect( stat_idx, effect.driver()->effectN( 1 ).average( effect ) );

  new dbc_proc_callback_t( effect.player, effect );
}

// Shadow of the Empyrean Requiem
// 1259518 Driver
// 1264325 Main target damage
// 1268775 Second target damage
// 1264337 Haste Buff
void shadow_of_the_empyrean_requiem( special_effect_t& effect )
{
  struct shadow_of_the_empyrean_requiem_damage_t : public generic_proc_t
  {
    buff_t* haste_buff;
    double hp_threshold;
    action_t* cleave;

    shadow_of_the_empyrean_requiem_damage_t( const special_effect_t& e, std::string_view n, unsigned id, buff_t* buff,
                                             action_t* cleave = nullptr )
      : generic_proc_t( e, n, id ),
        haste_buff( buff ),
        hp_threshold( e.driver()->effectN( 3 ).base_value() ),
        cleave( cleave )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );
      if ( cleave )
        add_child( cleave );
    }

    void execute() override
    {
      generic_proc_t::execute();
      if ( cleave && sim->target_non_sleeping_list.size() > 1 )
      {
        for ( auto& target : sim->target_non_sleeping_list )
        {
          if ( target != execute_state->target )
          {
            cleave->execute_on_target( target );
            return;
          }
        }
      }
    }

    void impact( action_state_t* s ) override
    {
      generic_proc_t::impact( s );

      if ( s->target->health_percentage() < hp_threshold )
        haste_buff->trigger();
    }
  };

  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1264337 ) )
                  ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 2 ).average( effect ) );

  auto second_target_damage = create_proc_action<shadow_of_the_empyrean_requiem_damage_t>(
      "shadow_of_the_empyrean_requiem_secondary", effect, 1268775, buff );
  second_target_damage->name_str_reporting = "Cleave";

  auto main_target_damage = create_proc_action<shadow_of_the_empyrean_requiem_damage_t>(
      "shadow_of_the_empyrean_requiem", effect, 1264325, buff, second_target_damage );

  effect.execute_action = main_target_damage;

  new dbc_proc_callback_t( effect.player, effect );
}

// Void Execution Mandate
// 1250557 Driver & Haste Buff
// 1263355 Debuff
// 1263357 Stacking Crit Buff
void void_execution_mandate( special_effect_t& effect )
{
  struct marked_for_execution_t : public generic_proc_t
  {
    buff_t* buff;
    marked_for_execution_t( const special_effect_t& e, std::string_view n, buff_t* b )
      : generic_proc_t( e, n, e.driver() ), buff( b )
    {
      target_debuff = e.trigger();
    }

    void impact( action_state_t* s ) override
    {
      generic_proc_t::impact( s );
      get_debuff( s->target )->trigger();
      buff->trigger();
    }
  };

  auto crit_buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1263357 ) )
                     ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 2 ).average( effect ) );

  auto haste_buff = create_buff<stat_buff_t>( effect.player, effect.driver() )
                      ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 3 ).average( effect ) )
                      ->set_expire_callback( [ crit_buff ]( buff_t*, int, timespan_t ) {
                        crit_buff->expire();
                      } );

  auto debuff = create_proc_action<marked_for_execution_t>( "marked_for_execution", effect, haste_buff );

  effect.execute_action = debuff;

  auto impending          = new special_effect_t( effect.player );
  impending->name_str     = "impending_execution_proc";
  impending->item         = effect.item;
  impending->spell_id     = effect.spell_id;
  impending->cooldown_    = 0_ms; // Cooldown is for on use effect, not the equip effect.
  impending->proc_flags2_ = PF2_ALL_HIT;
  effect.player->special_effects.push_back( impending );

  new dbc_proc_callback_t( effect.player, *impending );

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ debuff, crit_buff ]( auto, auto, player_t* t, auto ) {
      if ( debuff->get_debuff( t )->check() )
        crit_buff->trigger();
    } );
}

// Emberwing Feather
// 1250508 Driver & Haste Buff
// 1255853 Crit Debuff
// 1255856 Mastery Debuff
// 1255857 Vers Debuff
// TODO: What is the low chance? Not in data, needs testing.
void emberwing_feather( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Emberwing Feather: 'Low chance' for stat penalty is unknown. 10% is currently implemented as a placeholder value." );

  // Assume "low" chance means flat 10% chance for now until we have more testing data
  static constexpr double EMBERWING_BURN_CHANCE = 0.1;

  struct emberwing_heatwave_t : public generic_proc_t
  {
    buff_t* buff;
    std::array<buff_t*, 3> debuffs;

    emberwing_heatwave_t( const special_effect_t& e, std::string_view n )
      : generic_proc_t( e, n, e.driver() ), buff( nullptr )
    {
      cooldown->duration = 0_ms;  // Handled by the special effect

      buff = create_buff<stat_buff_t>( e.player, "emberwing_heatwave", e.driver() )
                 ->set_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 1 ).average( e ) )
                 ->set_cooldown( 0_ms );

      debuffs[ 0 ] = create_buff<stat_buff_t>( e.player, "emberwing_burn_crit", e.player->find_spell( 1255853 ) )
                       ->set_stat_from_effect_type( A_MOD_RATING, -e.driver()->effectN( 2 ).average( e ) )
                       ->set_name_reporting( "Crit" );

      debuffs[ 1 ] = create_buff<stat_buff_t>( e.player, "emberwing_burn_mast", e.player->find_spell( 1255856 ) )
                       ->set_stat_from_effect_type( A_MOD_RATING, -e.driver()->effectN( 2 ).average( e ) )
                       ->set_name_reporting( "Mastery" );

      debuffs[ 2 ] = create_buff<stat_buff_t>( e.player, "emberwing_burn_vers", e.player->find_spell( 1255857 ) )
                       ->set_stat_from_effect_type( A_MOD_RATING, -e.driver()->effectN( 2 ).average( e ) )
                       ->set_name_reporting( "Vers" );
    }

    void execute() override
    {
      generic_proc_t::execute();
      buff->trigger();

      if ( rng().roll( EMBERWING_BURN_CHANCE ) )
        rng().range( debuffs )->trigger();
    }
  };

  effect.execute_action = create_proc_action<emberwing_heatwave_t>( "emberwing_heatwave", effect );
}

// Ranger-Captain's Iridescent Insignia
// 1260265 Equip/Value Driver
// 1260266 Damage / On use Driver
void ranger_captains_iridescent_insignia( special_effect_t& effect )
{
  auto equip = find_special_effect( effect.player, 1260265 );
  assert( equip && "Ranger-Captain's Iridescent Insignia missing equip driver" );

  struct silverstrike_trick_shot_t : public generic_proc_t
  {
    silverstrike_trick_shot_t( const special_effect_t& e, std::string_view n ) : generic_proc_t( e, n, e.driver() )
    {}

    result_e calculate_result( action_state_t* ) const override
    {
      return RESULT_CRIT;
    }

    double composite_da_multiplier( const action_state_t* s ) const override
    {
      double m = generic_proc_t::composite_da_multiplier( s );

      // Assume this uses the highest crit chance
      if ( player->cache.spell_crit_chance() > player->cache.attack_crit_chance() )
        m *= 1.0 + player->cache.spell_crit_chance();
      else
        m *= 1.0 + player->cache.attack_crit_chance();

      return m;
    }
  };

  // set up the on-use
  auto damage = create_proc_action<silverstrike_trick_shot_t>( "silverstrike_trick_shot", effect );
  damage->base_dd_min = damage->base_dd_max = equip->driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  effect.execute_action = damage;

  // set up the equip
  equip->proc_flags2_ = PF2_CRIT;

  // set up the cooldown reduction, note both action and item cooldowns must be adjusted
  auto cdr = -timespan_t::from_seconds( equip->driver()->effectN( 2 ).base_value() );
  auto action_cd = damage->cooldown;
  auto item_cd = effect.player->get_cooldown( effect.cooldown_name() );

  effect.player->callbacks.register_callback_execute_function(
    equip->spell_id, [ cdr, item_cd, action_cd ]( auto, auto, auto, auto ) {
        action_cd->adjust( cdr );
        item_cd->adjust( cdr );
    } );

  new dbc_proc_callback_t( effect.player, *equip );
}

// Eye of the Drowning Void
// 1250601 Driver
// 1255476 Damage
// TODO: Does this have the increased damage per target hit?
void eye_of_the_drowning_void( special_effect_t& effect )
{
  auto damage = create_proc_action<generic_aoe_proc_t>( "eye_of_the_drowning_void", effect, effect.trigger() );
  damage->base_multiplier *= role_mult( effect );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );

  effect.execute_action = damage;
  new dbc_proc_callback_t( effect.player, effect );
}

// Latch's Crooked Hook
// 1254193 Use Driver
// 1255379 Equip
// 1255298 Ground Impact Damage
// 1254328 Main damage
// TODO: Does the aoe effect increase per target hit?
void latchs_crooked_hook( special_effect_t& effect )
{
  struct latchs_crooked_hook_t : public generic_proc_t
  {
    action_t* main_damage;
    action_t* impact_damage;

    latchs_crooked_hook_t( const special_effect_t& e, std::string_view n ) : generic_proc_t( e, n, e.driver() )
    {
      auto equip = find_special_effect( e.player, 1255379 );
      assert( equip && "Latch's Cooked Hook missing equip effect" );

      target_debuff      = e.driver();
      cooldown->duration = 0_ms;  // Handled by the special effect
      aoe                = -1;

      main_damage = create_proc_action<generic_proc_t>( "latchs_crooked_hook", e, 1254328 );
      main_damage->base_dd_min = main_damage->base_dd_max = equip->driver()->effectN( 2 ).average( e );
      main_damage->base_multiplier *= role_mult( e );

      impact_damage =
        create_proc_action<generic_aoe_proc_t>( "latchs_crooked_hook_impact", e, 1255298 );
      impact_damage->base_dd_min = impact_damage->base_dd_max = equip->driver()->effectN( 1 ).average( e );
      impact_damage->base_multiplier *= role_mult( e );

      main_damage->add_child( impact_damage );
    }

    buff_t* create_debuff( player_t* t ) override
    {
      auto debuff = generic_proc_t::create_debuff( t );
      debuff->set_expire_callback( [ &, t ]( buff_t*, int, timespan_t d ) {
        if ( d == 0_ms )
          impact_damage->execute_on_target( t );
      } );

      return debuff;
    }

    void execute() override
    {
      generic_proc_t::execute();
      assert( execute_state && "Latch's Crooked Hook unable to get execute state" );
      get_debuff( execute_state->target )->trigger();
    }

    void impact( action_state_t* s ) override
    {
      generic_proc_t::impact( s );
      main_damage->execute_on_target( s->target );
    }
  };

  auto missile = create_proc_action<latchs_crooked_hook_t>( "latchs_crooked_hook_missile", effect );

  effect.execute_action = missile;
}

// Lightspire Core
// 1250527 Driver & Passive Mastery Buff
// 1263768 Light mastery buff
// 1263762 Area Trigger
// TODO: Emulate not standing in the light
void lightspire_core( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, effect.driver(), effect.item )
                  ->set_rppm( RPPM_DISABLE )
                  ->set_chance( 1.01 );

  effect.player->register_on_arise_callback( effect.player, [ buff ] { buff->trigger(); } );

  auto light_buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1263768 ) )
                        ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 3 ).average( effect ) )
                        ->set_duration( effect.player->find_spell( 1263762 )->duration() )
                        ->set_duration_multiplier( effect.player->midnight_opts.lightspire_core_duration_multiplier );

  effect.custom_buff = light_buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// Magister's Alchemist Stone
// 1280591 Driver
// 299788 Strength Buff
// 299789 Agility Buff
// 299790 Int Buff
void magisters_alchemist_stone( special_effect_t& effect )
{
  auto stat = effect.player->convert_hybrid_stat( STAT_STR_AGI_INT );
  const spell_data_t* buff_spell;
  switch ( stat )
  {
    case STAT_STRENGTH:
      buff_spell = effect.player->find_spell( 299788 );
      break;
    case STAT_AGILITY:
      buff_spell = effect.player->find_spell( 299789 );
      break;
    default:
      buff_spell = effect.player->find_spell( 299790 );
      break;
  }

  effect.custom_buff = create_buff<stat_buff_t>( effect.player, buff_spell )
    ->add_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) );

  new dbc_proc_callback_t( effect.player, effect );
}

// Vaelgor's Final Stare
// 1259293 Driver
// 1260459 Nullsight
void vaelgors_final_stare( special_effect_t& e )
{
  unsigned equip_id = 1259293;
  auto equip        = find_special_effect( e.player, equip_id );
  assert( equip && "Vaelgor's final stare missing equip effect" );

  auto buff_spell    = e.driver();
  int stacks         = static_cast<int>( buff_spell->duration() / buff_spell->effectN( 3 ).period() );
  double buff_val    = equip->driver()->effectN( 1 ).average( e );
  double buff_stacks = buff_val / stacks;

  e.custom_buff = create_buff<stat_buff_t>( e.player, buff_spell )
                      ->set_stat_from_effect_type( A_MOD_RATING, buff_stacks )
                      ->set_max_stack( stacks )
                      ->set_reverse( true );
}

// Ever-collapsing Void Fissure
// 1253114 Driver and Buff
void evercollapsing_void_fissure( special_effect_t& e )
{
  struct evercollapsing_void_fissure_buff_t : public stat_buff_t
  {
    evercollapsing_void_fissure_buff_t( player_t* p, std::string_view name, const spell_data_t* s, special_effect_t& e )
      : stat_buff_t( p, name, s )
    {
      set_max_stack( static_cast<int>( s->duration() / s->effectN( 4 ).period() ) );
      set_stat_from_effect_type( A_MOD_RATING, s->effectN( 5 ).average( e ) );
    }

    double buff_stat_stack_amount( const buff_stat_t& stat, int s ) const override
    {
      return stat_buff_t::buff_stat_stack_amount( stat, std::max( 0, s - 1 ) );
    }
  };

  e.custom_buff = create_buff<evercollapsing_void_fissure_buff_t>( e.player, e.driver(), e );
}


// Locus-Walker's Ribbon
// 1259314 Driver
// 1259317 stat buff
// 1268058 stack buff
void locuswalkers_ribbon( special_effect_t& effect )
{
  struct riftwalkers_temptation_t : public stat_buff_t
  {
    buff_t* stack_buff;

    riftwalkers_temptation_t( player_t* p, std::string_view n, const spell_data_t* s, buff_t* stack_buff )
      : stat_buff_t( p, n, s ), stack_buff( stack_buff )
    {}

    double buff_stat_stack_amount( const buff_stat_t& stat, int s ) const override
    {
      return stat_buff_t::buff_stat_stack_amount( stat, s ) * ( 1.0 + stack_buff->check_stack_value() );
    }
  };

  struct locuswalkers_ribbon_t final : public dbc_proc_callback_t
  {
    stat_buff_t* stat_buff;
    buff_t* stack_buff;

    locuswalkers_ribbon_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {
      stack_buff = create_buff<buff_t>( e.player, e.trigger()->effectN( 2 ).trigger() )
                       ->set_freeze_stacks( true )
                       ->set_default_value( e.driver()->effectN( 2 ).percent() )
                       ->set_tick_callback( [ this ]( buff_t*, int, timespan_t ) {
                         if ( !stack_buff->player->in_combat && stack_buff->check() )
                           stack_buff->decrement();
                       } );

      stat_buff = create_buff<riftwalkers_temptation_t>( e.player, e.trigger(), stack_buff )
                      ->set_stat_from_effect_type( A_MOD_STAT, e.driver()->effectN( 1 ).average( e ) );
      stat_buff->set_refresh_behavior( buff_refresh_behavior::PANDEMIC );
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      stat_buff->trigger();
      stack_buff->trigger();
    }
  };

  new locuswalkers_ribbon_t( effect );
}

// Wraps of Cosmic Madness
// 1259153 Driver
// 1263614 Missile
// 1263393 Damage Spell (Cosmic Barrage)
// 1259103 Equip Driver
// 1263475 vfx?
void wraps_of_cosmic_madness( special_effect_t& effect )
{
  struct cosmic_madness_channel_t : public proc_spell_t
  {
    cosmic_madness_channel_t( const special_effect_t& e ) :
      proc_spell_t( "wraps_of_cosmic_madness", e.player, e.driver() )
    {
      unsigned equip_id = 1259103;
      auto equip        = find_special_effect( e.player, equip_id );
      assert( equip && "Wraps of Cosmic Madness missing equip effect" );

      channeled = true;

      auto missile_spell = e.player->find_spell( 1263614 );
      auto damage_spell = missile_spell->effectN( 1 ).trigger();
      auto missile_damage = equip->driver()->effectN( 1 ).average( e );

      auto cosmic_barrage = create_proc_action<generic_proc_t>( "cosmic_barrage_missile", e, missile_spell );
      auto damage = create_proc_action<generic_aoe_proc_t>( "cosmic_barrage_damage", e, damage_spell );
      damage->base_dd_min = damage->base_dd_max = missile_damage;
      damage->dual = true;

      tick_action = cosmic_barrage;
      cosmic_barrage->impact_action = damage;
      damage->stats = stats;
    }

    void execute() override
    {
      proc_spell_t::execute();

      // cancel the player-ready event triggered by use_item_t
      event_t::cancel( player->readying );

      // prevent auto attacks while channeling
      player->reset_auto_attacks( composite_dot_duration( execute_state ) );
    }

    void last_tick( dot_t* d ) override
    {
      // cache first since last_tick() will null out player->channeling
      bool was_channeling = player->channeling == this;

      proc_spell_t::last_tick( d );

      // restart the player since the player-ready from use_item_t was canceled
      if ( was_channeling && !player->readying )
        player->schedule_ready( rng().gauss( sim->channel_lag ) );
    }
  };

  effect.execute_action = create_proc_action<cosmic_madness_channel_t>( "wraps_of_cosmic_madness", effect );
}

// 1253113 driver
// 1266394 dot
// 1266403 crit buff
// 1266407 remaining dot pop
void voidreapers_libram( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Void-Reaper's Libram: Sacred Text dot is assumed to be able to proc while Sacred Duty buff is up." );

  struct voidreapers_libram_cb_t : public dbc_proc_callback_t
  {
    action_t* dot_action;
    action_t* pop_action;
    buff_t* crit_buff;

    voidreapers_libram_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {
      dot_action = create_proc_action<generic_proc_t>( "sacred_text", e, 1266394 );
      dot_action->base_td = e.driver()->effectN( 1 ).average( e );

      pop_action = create_proc_action<generic_proc_t>( "text_ignite", e, 1266407 );
      dot_action->add_child( pop_action );

      crit_buff = create_buff<stat_buff_t>( e.player, e.player->find_spell( 1266403 ) )
        ->set_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 2 ).average( e ) );
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      if ( auto dot = dot_action->find_dot( t ); dot && dot->is_ticking() )
      {
        assert( dot->current_action == dot_action );

        pop_action->execute_on_target( t, dot->tick_damage_over_remaining_time() );
        crit_buff->trigger();
      }
      else
      {
        dot_action->execute_on_target( t );
      }
    }
  };

  new voidreapers_libram_cb_t( effect );
}

// 1250589 driver
// 1264146 aoe
// 1264156 heal
void crawling_plague( special_effect_t& effect )
{
  auto aoe = create_proc_action<generic_aoe_proc_t>( "crawling_plague", effect, 1264146 );
  aoe->base_dd_min = aoe->base_dd_max = effect.driver()->effectN( 1 ).average( effect );

  auto heal = create_proc_action<generic_heal_t>( "crawling_plague_heal", effect, 1264156 );
  heal->base_dd_min = heal->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
  heal->name_str_reporting = "Heal";

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ aoe, heal ]( auto, auto, auto, auto ) {
      aoe->execute();
      heal->execute();
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1250541 driver
// 1264613 dot
void echo_of_the_evercurse( special_effect_t& effect )
{
  auto dot = create_proc_action<generic_proc_t>( "echo_of_the_evercurse", effect, 1264613 );
  auto orig_td = effect.driver()->effectN( 1 ).average( effect );
  dot->base_td = orig_td;

  effect.execute_action = dot;

  new dbc_proc_callback_t( effect.player, effect );

  auto _mul = effect.driver()->effectN( 2 ).percent();

  effect.player->register_on_kill_callback( [ dot, orig_td, _mul ]( player_t* t ) {
    if ( auto d = dot->find_dot( t ); d && d->is_ticking() )
    {
      auto dam = d->tick_damage_over_remaining_time() * _mul;
      auto ticks = d->ticks_left_fractional();
      auto new_td = dam / ticks;

      if ( const auto& tl = dot->target_list(); !tl.empty() )
      {
        auto new_target = dot->rng().range( tl );
        dot->base_td = new_td;
        dot->execute_on_target( new_target );
        dot->base_td = orig_td;
      }
    }
  } );
}

// 1250546 driver
// 1264374 aoe
// 1264404 buff
void mindpiercers_sigil( special_effect_t& effect )
{
  auto aoe = create_proc_action<generic_aoe_proc_t>( "voidtorn_eruption", effect, 1264374 );
  aoe->base_dd_min = aoe->base_dd_max = effect.driver()->effectN( 1 ).average( effect );

  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1264404 ) )
    ->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 2 ).average( effect ) );

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ aoe, buff ]( auto, auto, player_t* t, auto ) {
      aoe->execute_on_target( t );
      buff->trigger();
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1258283 on-use
// 1258275 equip
// 1263721 damage driver
// 1263725 damage
// 1263727 shield NYI
void litany_of_lightblind_wrath( special_effect_t& effect )
{
  auto equip = find_special_effect( effect.player, 1258275 );
  assert( equip && "Litany of Lightblind Wrath missing equip effect" );

  struct beacon_of_lightblind_wrath_buff_t : public buff_t
  {
    player_t* target = nullptr;

    beacon_of_lightblind_wrath_buff_t( player_t* p, std::string_view n, const spell_data_t* s ) : buff_t( p, n, s )
    {
      set_initial_stack_to_max_stack();
    }

    bool trigger( int s, double v, double c, timespan_t d ) override
    {
      auto ret = buff_t::trigger( s, v, c, d );
      if ( ret )
        target = player->target;

      return ret;
    }

    void reset() override
    {
      buff_t::reset();
      target = nullptr;
    }
  };

  // create on-use stacks
  auto beacon = create_buff<beacon_of_lightblind_wrath_buff_t>( effect.player, effect.driver() );
  effect.custom_buff = beacon;

  // create damage
  auto damage = create_proc_action<generic_proc_t>( "beacon_of_lightblind_wrath", effect, 1263725 );
  damage->base_dd_min = damage->base_dd_max = equip->driver()->effectN( 1 ).average( effect );

  // set up driver to proc damage & consume stacks
  auto driver = new special_effect_t( effect.player );
  driver->name_str = "litany_of_lightblind_wrath_driver";
  driver->spell_id = effect.trigger()->id();
  effect.player->special_effects.push_back( driver );

  effect.player->callbacks.register_callback_execute_function(
    driver->spell_id, [ beacon, damage ]( auto, auto, auto, auto ) {
      assert( beacon->target && "Beacon of Lightblind Wrath has no target." );

      damage->execute_on_target( beacon->target );
      beacon->decrement();
    } );

  auto cb = new dbc_proc_callback_t( effect.player, *driver );
  cb->activate_with_buff( beacon );
}

// 71563 on-use
// 71564 buff + driver
void deadly_precision( special_effect_t& effect )
{
  // create buff
  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 71564 ), effect.item )
    ->set_initial_stack_to_max_stack();

  effect.custom_buff = buff;

  // setup the driver to consume the buff
  auto driver = new special_effect_t( effect.player );
  driver->name_str = "deadly_precision_driver";
  driver->spell_id = buff->data().id();
  driver->proc_flags2_ = PF2_CRIT;
  effect.player->special_effects.push_back( driver );

  effect.player->callbacks.register_callback_execute_function( driver->spell_id, [ buff ]( auto, auto, auto, auto ) {
    buff->decrement();
  } );

  auto cb = new dbc_proc_callback_t( effect.player, *driver );
  cb->activate_with_buff( buff );
}

// 1258535 driver
// 1258534 buff
void volatile_void_suffuser( special_effect_t& effect )
{
  // create buff
  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1258534 ) );
  buff->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) );
    buff->set_stack_behavior( buff_stack_behavior::ASYNCHRONOUS );

  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Volatile Void Suffuser: Implementation may incorrectly over trigger on some DPS specs. Flags are Yellow Melee, Heal, Helpful Periodic." );

  effect.custom_buff = buff;
}

// On use Driver 1272693
// Other Driver 1272690
// Damage Spell 1272720
// Leech Buff 1272698
void astalors_anguish_agitator( special_effect_t& e )
{
  auto other_driver = e.player->find_spell( 1272690 );

  auto proj_spell = e.player->find_spell( 1272720 );
  auto buff_spell = e.player->find_spell( 1272698 );

  auto projectile = create_proc_action<generic_proc_t>( util::tokenize_fn( proj_spell->name_cstr() ), e,
                                                                proj_spell->name_cstr(), proj_spell );
  projectile->base_dd_min = projectile->base_dd_max = other_driver->effectN( 1 ).average( e );

  auto leech_buff = create_buff<stat_buff_t>( e.player, util::tokenize_fn( buff_spell->name_cstr() ), buff_spell );
  leech_buff->set_stat_from_effect_type( A_MOD_RATING, other_driver->effectN( 2 ).average( e ) );

  e.execute_action = projectile;
  e.custom_buff    = leech_buff;
}

// 1247568 crit driver
// 1247569 haste driver
// 1247570 mastery driver
// 1247571 versatility driver
void drum_of_renewed_bonds( special_effect_t& effect )
{
  auto buff_name = fmt::format( "{}_{}", effect.trigger()->name_cstr(), "renewed_bonds" );
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, buff_name, effect.trigger() )
    ->set_name_reporting( "Renewed Bonds" );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1253120 Driver
// 1266300 Ally Buff
// 1266299 Player Buff
void glorious_crusaders_keepsake( special_effect_t& e )
{
  struct glorious_crusaders_keepsake_cb_t : public dbc_proc_callback_t
  {
    target_specific_t<std::unordered_map<stat_e, buff_t*>> buffs;
    std::unordered_map<size_t, bool> valid_party_targets;
    const spell_data_t* player_buff;
    const spell_data_t* ally_buff;
    double player_value;
    double ally_value;

    glorious_crusaders_keepsake_cb_t( const special_effect_t& e )
      : dbc_proc_callback_t( e.player, e ),
        buffs{ true },
        valid_party_targets(),
        player_buff( e.player->find_spell( 1266299 ) ),
        ally_buff( e.player->find_spell( 1266300 ) ),
        player_value( e.driver()->effectN( 1 ).average( e ) ),
        ally_value( e.driver()->effectN( 2 ).average( e ) )
    {
      create_buffs( effect.player );
    }

    // Adapted create all buffs.
    void create_all_buffs( player_t* target, const special_effect_t& effect_, const spell_data_t* buff_data,
                           double amount, std::function<void( stat_e, buff_t* )> add_fn )
    {
      auto buff_name = util::tokenize_fn( buff_data->name_cstr() );

      for ( const auto& eff : buff_data->effects() )
      {
        if ( eff.type() != E_APPLY_AURA || eff.subtype() != A_MOD_RATING )
          continue;

        auto stats = util::translate_all_rating_mod( eff.misc_value1() );

        std::vector<std::string_view> stat_strs;
        range::transform( stats, std::back_inserter( stat_strs ), &util::stat_type_abbrev );

        auto name = fmt::format( "{}_{}", buff_name, util::string_join( stat_strs, "_" ) );

        if ( auto buff = buff_t::find( target, name ) )
        {
          add_fn( stats.front(), buff );
          continue;
        }

        auto buff = make_buff<stat_buff_t>( actor_pair_t{ target, target }, name, buff_data )
                        ->add_stat( stats.front(), amount ? amount : eff.average( effect_ ) )
                        ->set_name_reporting( util::string_join( stat_strs ) );

        if ( target != effect_.player )
          buff->set_refresh_behavior( buff_refresh_behavior::DISABLED );

        if ( add_fn )
          add_fn( stats.front(), buff );
      }
    }

    void create_buffs( player_t* target_player )
    {
      if ( buffs[ target_player ] )
        return;

      auto buff_spell = effect.player == target_player ? player_buff : ally_buff;
      auto buff_value = effect.player == target_player ? player_value : ally_value;

      buffs[ target_player ] = new std::unordered_map<stat_e, buff_t*>();

      create_all_buffs( target_player, effect, buff_spell, buff_value, [ & ]( stat_e s, buff_t* b ) {
        ( *buffs[ target_player ] )[ s ] = b;
      } );
    }

    bool valid_player( player_t* target_player )
    {
      if ( target_player == effect.player )
        return false;

      if ( valid_party_targets[ target_player->actor_index ] )
        return valid_party_targets[ target_player->actor_index ];

      valid_party_targets[ target_player->actor_index ] = find_special_effect( target_player, effect.trigger()->id() );
      return valid_party_targets[ target_player->actor_index ];
    }

    buff_t* highest_buff( player_t* target_player )
    {
      create_buffs( target_player );

      return buffs[ target_player ]->at( util::highest_stat( target_player, secondary_ratings ) );
    }

    buff_t* lowest_buff( player_t* target_player )
    {
      create_buffs( target_player );

      return buffs[ target_player ]->at( util::lowest_stat( target_player, secondary_ratings ) );
    }

    buff_t* get_buff( player_t* target_player )
    {
      return target_player == effect.player ? highest_buff( target_player ) : lowest_buff( target_player );
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      get_buff( effect.player )->trigger();

      if ( !effect.player->sim->single_actor_batch && effect.player->sim->player_non_sleeping_list.size() > 1 )
      {
        int buffs_applied = 0;
        for ( auto player : effect.player->sim->player_non_sleeping_list )
        {
          if ( player->is_sleeping() || player->is_pet() )
            continue;

          if ( valid_player( player ) )
          {
            get_buff( player )->trigger();
            if ( ++buffs_applied >= 4 )
              break;
          }
        }
      }
    }
  };

  new glorious_crusaders_keepsake_cb_t( e );
}

// 1254752 Driver
// 1254577 Buff - Create the buff {target, target} -> it's a shared buff.
// 1254534 Projectile
void refueling_orb( special_effect_t& e )
{
  struct refueling_orb_cb_t : public dbc_proc_callback_t
  {
    double refueling_orb_heal_chance;
    int chain_targets;
    double velocity;
    timespan_t min_travel;
    const spell_data_t* buff_data;
    double stat_amount;

    refueling_orb_cb_t( const special_effect_t& e )
      : dbc_proc_callback_t( e.player, e ),
        refueling_orb_heal_chance( effect.player->midnight_opts.refueling_orb_heal_chance ),
        chain_targets( effect.player->find_spell( 1254534 )->effectN( 1 ).chain_target() ),
        velocity( effect.player->find_spell( 1254534 )->missile_speed() ),
        min_travel( timespan_t::from_seconds( effect.player->find_spell( 1254534 )->missile_min_duration() ) ),
        buff_data( effect.player->find_spell( 1254577 ) ),
        stat_amount( effect.driver()->effectN( 2 ).average( effect ) )
    {}

    buff_t* create_debuff( player_t* t ) override
    {
      return make_buff<stat_buff_t>( actor_pair_t( t, listener ), "refueling_orb", buff_data )
        ->set_stat_from_effect_type( A_MOD_RATING, stat_amount );
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      if ( effect.player->sim->player_non_sleeping_list.size() == 1 )
      {
        get_debuff( effect.player )->trigger();
      }
      else
      {
        auto allies = effect.player->sim->player_non_sleeping_list.data(); // make a copy

        if ( auto it = std::find( allies.begin(), allies.end(), effect.player ); it != allies.end() )
          std::iter_swap( it, std::prev ( allies.end() ) );

        timespan_t total_travel_time = 0_s;
        player_t* previous_target    = effect.player;

        for ( int i = 0; i < chain_targets; i++ )
        {
          auto target_iterator = rng().range( allies.begin(), std::prev( allies.end() ) );
          player_t* target     = *target_iterator;
          std::iter_swap( target_iterator, std::prev( allies.end() ) );

          total_travel_time += std::max(
              min_travel, timespan_t::from_seconds( previous_target->get_player_distance( *target ) / velocity ) );

          if ( !rng().roll( refueling_orb_heal_chance ) )
          {
            make_event( effect.player->sim, total_travel_time, [ this, target ] { get_debuff( target )->trigger(); } );
          }

          previous_target = target;
        }
      }
    }
  };

  new refueling_orb_cb_t( e );
}

// Driver 1253112
// Damage 1266366
// Missile 1 1266370
// Missile 2 1266371
// Missile 3 1266372
void sylvan_wakrapuku( special_effect_t& effect )
{
  auto damage         = create_proc_action<generic_aoe_proc_t>( "DiveBomb", effect, 1266366 );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  struct sylvan_wakrapuku_cb_t : public dbc_proc_callback_t
  {
    action_t* divebomb;
    sylvan_wakrapuku_cb_t( const special_effect_t& e, action_t* divebomb )
      : dbc_proc_callback_t( e.player, e ), divebomb( divebomb )
    {
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      for ( auto travel_time : { 0.5, 1.0, 1.5 } )
      {
        divebomb->min_travel_time = travel_time;
        divebomb->execute_on_target( t );
      }
    }
  };

  new sylvan_wakrapuku_cb_t( effect, damage );
}

// 1272091 driver
// 1277482 buff
// 1255685 protocol of violence (higher rppm?)
// 1255687 protocol of sustenance (longer duration?)
// 1255688 protocol of predation (higher buff value?)
void crucible_of_erratic_energies( special_effect_t& effect )
{
  double stat_value = effect.driver()->effectN( 1 ).average( effect );
  // Predation increases the crit rating provided by 20%.
  if ( effect.player->midnight_opts.crucible_of_erratic_energies_predation )
    stat_value *= 1.0 + effect.driver()->effectN( 4 ).percent();

  // Without Voilence selected, this behaves as if it were 2rppm, not 4rppm.
  if ( !effect.player->midnight_opts.crucible_of_erratic_energies_violence )
    effect.rppm_modifier_ = 1.0 / effect.driver()->effectN( 3 ).base_value();

  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1277482 ) )
    ->set_stat_from_effect_type( A_MOD_RATING, stat_value );

  // Protocol of Sustenance doubles the buff duration.
  if ( effect.player->midnight_opts.crucible_of_erratic_energies_sustenance )
    buff->set_duration( buff->data().duration() * effect.driver()->effectN( 5 ).base_value() );

  effect.custom_buff = buff;

  effect.proc_flags2_ = PF2_LANDED;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1255278 driver
// 1255296 missile trigger
// 1255357 debuff
void tangle_of_vibrant_vines( special_effect_t& effect )
{
  auto missile = create_proc_action<generic_proc_t>( "tangle_of_vibrant_vines_missile", effect, effect.trigger() );
  auto debuff = create_proc_action<generic_proc_t>( "tangle_of_vibrant_vines", effect, 1255357 );

  debuff->base_td = effect.driver()->effectN( 2 ).average( effect );
  missile->impact_action = debuff;
  effect.execute_action = missile;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1260633 driver
// 1260627 damage
// 1263141 absorb
void gloomspattered_dreadscale( special_effect_t& effect )
{
  struct fractional_absorb_t : public absorb_buff_t
  {
    double absorb_fraction;

    fractional_absorb_t( player_t* player, std::string_view name, const spell_data_t* spell,
                         const item_t* item = nullptr )
      : absorb_buff_t( player, name, spell, item ), absorb_fraction( 1.0 )
    {
    }

    double consume( double amount, action_state_t* state = nullptr ) override
    {
      return absorb_buff_t::consume( amount * absorb_fraction, state );
    }

    absorb_buff_t* set_absorb_fraction( double fraction )
    {
      absorb_fraction = fraction;
      return this;
    }
  };

  struct gloomspattered_dreadscale_t : public generic_aoe_proc_t
  {
    buff_t* absorb;
    double shield_amount;

    gloomspattered_dreadscale_t( const special_effect_t& effect )
      : generic_aoe_proc_t( effect, "gloomspattered_dreadscale", effect.driver(), true ), shield_amount( 0 )
    {
      auto equip = find_special_effect( effect.player, 1260627 );
      assert( equip && "Gloom-Spattered Dreadscale missing equip effect" );

      base_dd_min = base_dd_max = equip->driver()->effectN( 1 ).average( effect );

      auto absorb_spell = effect.player->find_spell( 1263141 );
      absorb = create_buff<fractional_absorb_t>( effect.player, name(), absorb_spell )
                   ->set_absorb_fraction( absorb_spell->effectN( 2 ).percent() )
                   ->set_absorb_source( effect.player->get_stats( "gloomspattered_dreadscale_absorb", this ) );
    }

    void execute() override
    {
      generic_aoe_proc_t::execute();

      absorb->trigger( -1, shield_amount );
      shield_amount = 0;
    }

    void impact( action_state_t* state ) override
    {
      generic_aoe_proc_t::impact( state );

      shield_amount += state->result_amount;
    }
  };

  effect.execute_action = create_proc_action<gloomspattered_dreadscale_t>( "gloomspattered_dreadscale", effect );
}

// 1284696 driver
// 1284698 buff
void sporelords_mycelium( special_effect_t& effect )
{
  std::unordered_map<stat_e, buff_t*> buffs;
  auto value = effect.driver()->effectN( 1 ).average( effect );

  create_all_stat_buffs( effect, effect.trigger(), value, [ &buffs, value ]( stat_e s, buff_t* b ) {
    // don't need a separate leech buff
    if ( s == STAT_LEECH_RATING )
      return;

    // add leech stat
    debug_cast<stat_buff_t*>( b )->add_stat_from_effect( 5, value );

    buffs[ s ] = b;
  } );

  new dbc_proc_callback_t( effect.player, effect );

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ buffs, p = effect.player ]( auto, auto, auto, auto ) {
      auto stat = p->rng().range( secondary_ratings );
      for ( auto [ s, b ] : buffs )
      {
        if ( s == stat )
          b->trigger();
        else
          b->expire();
      }
    } );
}

// Wavecaller's Seastone
// 1295058 Driver
// 1295057 Tidal Insight Buff
void wavecallers_seastone( special_effect_t& effect )
{
  struct tidal_insight_buff_t : public stat_buff_t
  {
    tidal_insight_buff_t( player_t* p, std::string_view n, const spell_data_t* s ) : stat_buff_t( p, n, s )
    {
      set_stack_change_callback( []( buff_t* b, int, int new_ ) {
        if ( new_ == b->max_stack() )
          make_event( *b->sim, 0_ms, [ b ] { b->set_reverse( true ); } );
      } );

      set_expire_callback( []( buff_t* b, int, timespan_t ) {
        make_event( *b->sim, 0_ms, [ b ] { b->set_reverse( false ); } );
      } );
    }

    void reset() override
    {
      stat_buff_t::reset();
      set_reverse( false );
    }
  };

  effect.custom_buff =
      create_buff<tidal_insight_buff_t>( effect.player, "tidal_insight", effect.player->find_spell( 1295057 ) )
          ->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) );

  new dbc_proc_callback_t( effect.player, effect );
}

// Vile Vial of Volatile Venom
// 1293316 on-use buff (Empowering Venom)
// 1295123 debuff (Debilitating Venom), applies once the buff fades
// 1295179 equip
void vile_vial_of_volatile_venom( special_effect_t& effect )
{
  // NOTE: the buff/debuff use old-style with the coeffs being present on the buff/debuff spell data
  // A secondary equip effect is also attached to the item as per the modern-style of having a separate
  // coeff driver. For simplicity's sake we have it automatically handled as per the old system, but
  // this may need to be updated if spell data changes in the future

  // placeholder action to trigger buffs
  struct vile_vial_of_volatile_venom_t : public action_t
  {
    std::vector<buff_t*> buffs;
    std::vector<buff_t*> debuffs;

    vile_vial_of_volatile_venom_t( const special_effect_t& e )
      : action_t( action_e::ACTION_OTHER, "empowering_venom", e.player, e.driver() )
    {
      background = quiet = true;
      callbacks = false;

      auto debuff_data = e.player->find_spell( 1295123 );

      create_all_stat_buffs( e, debuff_data, 0, [ this ]( stat_e, buff_t* b ) { debuffs.push_back( b ); } );

      create_all_stat_buffs( e, e.driver(), 0, [ this ]( stat_e, buff_t* b ) {
        b->set_cooldown( 0_ms );
        // The debuff rolls a stat independently of the stat granted by the buff
        b->set_expire_callback( [ this ]( buff_t*, int, timespan_t ) {
          player->rng().range( debuffs )->trigger();
        } );
        buffs.push_back( b );
      }, true );
    }

    void execute() override
    {
      player->rng().range( buffs )->trigger();
    }
  };

  effect.execute_action = create_proc_action<vile_vial_of_volatile_venom_t>( "empowering_venom", effect );
}

// Fang of Umbral Malignance
// 1295219 Driver
// 1305853 Umbral Malignance DoT
// 1305854 Bursting Malignance AoE
void fang_of_umbral_malignance( special_effect_t& effect )
{
  auto burst = create_proc_action<generic_aoe_proc_t>( "bursting_malignance", effect, 1305854 );
  burst->base_multiplier *= role_mult( effect );

  struct fang_cb_t : public dbc_proc_callback_t
  {
    action_t* dot;

    fang_cb_t( const special_effect_t& e, action_t* burst_action ) : dbc_proc_callback_t( e.player, e )
    {
      dot                      = create_proc_action<generic_proc_t>( "umbral_malignance", e, 1305853 );
      dot->dot_max_stack       = dot->data().max_stacks();
      dot->base_td             = e.driver()->effectN( 1 ).average( e );
      dot->base_td_multiplier *= role_mult( e );
      dot->add_child( burst_action );
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      dot->execute_on_target( t );
    }
  };

  auto cb        = new fang_cb_t( effect, burst );
  auto burst_pct = effect.driver()->effectN( 2 ).percent();

  effect.player->register_on_kill_callback( [ cb, burst, burst_pct ]( player_t* t ) {
    if ( t->sim->event_mgr.canceled )
      return;

    if ( auto d = cb->dot->find_dot( t ); d && d->is_ticking() )
    {
      burst->base_dd_min = burst->base_dd_max = d->tick_damage_over_remaining_time() * burst_pct;
      burst->execute();

      for ( auto new_target : cb->dot->target_list() )
      {
        cb->dot->execute_on_target( new_target );
      }
    }
  } );
}

// Gebbo's Bottomless Bag
// 1292291 driver
//  e1 seashell (1292299)   : crit, ramps up over duration (also a self-dot via e5, ignored)
//  e2 scroll (1306870)     : mastery, decaying to 0 over duration
//  e3 totem (1292300)      : vers, starting bank
//  e4 gralstone (1308012)  : haste
//  e6 salmon (1308013)     : all 4 secondaries
//  e7 voidfin (1308014)    : all 4 secondaries, debuff
//  e8 totem (1292300)      : vers, per-cast decrement
void gebbos_bottomless_bag( special_effect_t& effect )
{
  constexpr int default_ticks = 12;

  auto salmon = create_buff<stat_buff_t>( effect.player, "50lb_midnight_salmon",
                                          effect.player->find_spell( 1308013 ) );
  for ( auto s : secondary_ratings )
    salmon->add_stat( s, effect.driver()->effectN( 6 ).average( effect ) );

  auto gralstone = create_buff<stat_buff_t>( effect.player, "slick_and_slimy_gralstone",
                                              effect.player->find_spell( 1308012 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 4 ).average( effect ) );

  auto voidfin = create_buff<stat_buff_t>( effect.player, "rotting_voidfin",
                                            effect.player->find_spell( 1308014 ) );
  for ( auto s : secondary_ratings )
    voidfin->add_stat( s, -effect.driver()->effectN( 7 ).average( effect ) );

  // reverse + period ticks the stacks down 1/sec, draining to 0 by the time it expires
  auto scroll = create_buff<stat_buff_t>( effect.player, "tattered_tortollan_scroll",
                                           effect.player->find_spell( 1306870 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 2 ).average( effect ) / default_ticks )
    ->set_max_stack( default_ticks )
    ->set_reverse( true )
    ->set_period( 1_s );

  // non-reverse + period ramps the stacks up 1/sec instead
  auto seashell = create_buff<stat_buff_t>( effect.player, "seriously_sharp_seashell",
                                             effect.player->find_spell( 1292299 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) )
    ->set_max_stack( default_ticks )
    ->set_period( 1_s );

  // drains per cast, until the bank is empty
  auto totem_decrement = effect.driver()->effectN( 8 ).average( effect );
  auto totem_stacks = std::max(
      1, as<int>( std::lround( effect.driver()->effectN( 3 ).average( effect ) / totem_decrement ) ) );
  auto totem = create_buff<stat_buff_t>( effect.player, "brittle_torga_totem",
                                          effect.player->find_spell( 1292300 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, totem_decrement )
    ->set_max_stack( totem_stacks )
    ->set_internal_cooldown( 0_ms ) // Handled by the special effect
    ->set_initial_stack( totem_stacks );

  struct totem_drain_cb_t : public dbc_proc_callback_t
  {
    buff_t* totem;

    totem_drain_cb_t( const special_effect_t& e, buff_t* t ) : dbc_proc_callback_t( e.player, e ), totem( t )
    {}

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      totem->decrement();
    }
  };

  auto totem_drain          = new special_effect_t( effect.player );
  totem_drain->name_str     = "brittle_torga_totem_drain";
  totem_drain->spell_id     = totem->data().id();
  totem_drain->cooldown_    = totem->data().internal_cooldown();
  totem_drain->proc_flags2_ = PF2_ALL_HIT;
  effect.player->special_effects.push_back( totem_drain );

  auto totem_drain_cb = new totem_drain_cb_t( *totem_drain, totem );
  totem_drain_cb->activate_with_buff( totem, true );

  std::array<buff_t*, 6> artifacts{ { salmon, gralstone, voidfin, scroll, seashell, totem } };

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ artifacts ]( dbc_proc_callback_t*, const spell_data_t*, player_t* p, action_state_t* ) {
      p->rng().range( artifacts )->trigger();
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// Voracious Heart of Ula'tek
// 1297760 values
// 1297761 Buff
// 1305376 Stacking Buff
// 1305374 Damage
void voracious_heart_of_ulatek( special_effect_t& effect )
{
  auto equip = effect.player->find_spell( 1297760 );
  assert( equip && "Voracious Heart of Ula'tek missing equip effect" );

  double stat_value = equip->effectN( 1 ).average( effect );
  double stack_value = equip->effectN( 3 ).average( effect );

  auto stacking =
      create_buff<stat_buff_t>( effect.player, "devoured_strength", effect.player->find_spell( 1305376 ) )
          ->set_stat_from_effect( effect.player->convert_hybrid_stat( STAT_STR_AGI_INT ) == STAT_STRENGTH ? 2 : 1,
                                  stack_value );

  auto buff = create_buff<stat_buff_t>( effect.player, "voracious_heart_of_ulatek", effect.driver() )
                  ->set_stat_from_effect(
                      effect.player->convert_hybrid_stat( STAT_STR_AGI_INT ) == STAT_STRENGTH ? 1 : 2, stat_value )
                  ->set_rppm( RPPM_DISABLE )
                  ->set_cooldown( 0_ms )
                  ->set_expire_callback( [ stacking ]( buff_t*, int, timespan_t ) { stacking->expire(); } );

  struct devour_morsel_t : public generic_proc_t
  {
    buff_t* buff;
    devour_morsel_t( const special_effect_t& e, const spell_data_t* equip, buff_t* buff )
      : generic_proc_t( e, "devour_morsel", e.player->find_spell( 1305374 ) ), buff( buff )
    {
      base_dd_min = base_dd_max = equip->effectN( 2 ).average( e );
      // role mult not found in spell description
      base_multiplier *= role_mult( e.player );
    }

    void execute() override
    {
      generic_proc_t::execute();
      if ( buff )
        buff->trigger();
    }
  };

  auto damage = create_proc_action<devour_morsel_t>( "devour_morsel", effect, equip, stacking );

  auto equip_se = new special_effect_t( effect.player );
  equip_se->name_str = "voracious_heart_of_ulatek_equip_driver";
  equip_se->spell_id = effect.spell_id;
  equip_se->execute_action = damage;
  equip_se->proc_flags2_   = PF2_ALL_HIT;  // TODO: confirm
  equip_se->cooldown_      = 0_ms;
  equip_se->cooldown_category_ = 0;
  effect.player->special_effects.push_back( equip_se );
  auto cb = new dbc_proc_callback_t( effect.player, *equip_se );
  cb->activate_with_buff( buff );

  effect.custom_buff = buff;
}

// 1297908 driver
// 1297911 equip driver
// 1307222 Venom Splatter
void font_of_venomous_rage( special_effect_t& effect )
{
  struct font_channel_t : public proc_spell_t
  {
    action_t* venom_splatter;

    font_channel_t( const special_effect_t& e ) :
      proc_spell_t( "font_of_venomous_rage", e.player, e.driver() )
    {
      unsigned equip_id = 1297911;
      auto equip = find_special_effect( e.player, equip_id );
      assert( equip && "Font of Venomous Rage missing equip effect" );

      channeled = true;

      unsigned num_ticks = as<unsigned>( dot_duration / base_tick_time ) + tick_on_application;

      base_td = equip->driver()->effectN( 1 ).average( e ) / ( num_ticks );
      base_td_multiplier *= role_mult( e );

      venom_splatter = create_proc_action<generic_aoe_proc_t>( "venom_splatter", e, e.player->find_spell( 1307222 ), false );

      venom_splatter->base_dd_min = venom_splatter->base_dd_max = equip->driver()->effectN( 2 ).average( e ) / ( num_ticks );
      venom_splatter->base_multiplier *= role_mult( e );
      venom_splatter->dual = true;
      venom_splatter->target_filter_callback = secondary_targets_only();
      venom_splatter->split_aoe_damage = false;
      venom_splatter->reduced_aoe_targets = 8;
      add_child( venom_splatter );
    }

    void execute() override
    {
      proc_spell_t::execute();
      event_t::cancel( player->readying );
      player->reset_auto_attacks( composite_dot_duration( execute_state ) );
    }

    void tick( dot_t* d ) override
    {
      proc_spell_t::tick( d );
      venom_splatter->execute_on_target( d->target );
    }

    void last_tick( dot_t* d ) override
    {
      bool was_channeling = player->channeling == this;
      proc_spell_t::last_tick( d );
      if ( was_channeling && !player->readying )
        player->schedule_ready( rng().gauss( sim->channel_lag ) );
    }
  };

  effect.execute_action = create_proc_action<font_channel_t>( "font_of_venomous_rage", effect );
}

// Stormbound Emblem of Dazar
// 1295275 on-use driver (The King's Unyielding Wind), 2 sec channel ticking every 0.5 sec
// 1294744 equip
// 1294745 Haste buff
void stormbound_emblem_of_dazar( special_effect_t& effect )
{
  // Each completed channel tick extends the Haste buff duration by 5sec,
  // rather than the buff only being granted on full channel completion.
  // Interrupting the channel early keeps whatever duration has accumulated so far.
  auto buff_spell = effect.player->find_spell( 1294745 );
  assert( buff_spell->ok() && "Stormbound Emblem of Dazar buff spell not found" );
  auto value_spell = effect.player->find_spell( 1294744 );
  assert( value_spell->ok() && "Stormbound Emblem of Dazar value spell not found" );

  auto buff = create_buff<stat_buff_t>( effect.player, buff_spell )
    ->set_stat_from_effect_type( A_MOD_RATING, value_spell->effectN( 1 ).average( effect ) );

  struct stormbound_emblem_of_dazar_t : public proc_spell_t
  {
    buff_t* buff;
    action_t* use_action;  // if this exists, then we're prechanneling via the APL

    stormbound_emblem_of_dazar_t( const special_effect_t& e, buff_t* b )
      : proc_spell_t( "the_kings_unyielding_wind", e.player, e.driver(), e.item ), buff( b ), use_action( nullptr )
    {
      channeled             = true;
      harmful               = false;
      effect                = &e;

      target                = player;

      for ( auto a : player->action_list )
      {
        if ( a->action_list && a->action_list->name_str == "precombat" && a->name_str == "use_item_" + item->name_str )
        {
          a->harmful = harmful;  // pass down harmful to allow action_t::init() precombat check bypass
          use_action = a;
          use_action->base_execute_time = 2_s;
          break;
        }
      }

      for ( auto a : player->action_list )
      {
        if ( a->action_list && a->name_str == "use_item_" + item->name_str )
        {
          a->target = player;
        }
      }
    }

    void execute() override
    {
      target = player;
      if ( !player->in_combat )  // if precombat...
      {
        if ( use_action )  // ...and use_item exists in the precombat apl
        {
          precombat_buff();
        }
      }
      else
      {
        proc_spell_t::execute();
        event_t::cancel( player->readying );
        // prevent auto attacks while channeling
        player->reset_auto_attacks( composite_dot_duration( execute_state ) );
      }
    }

    void last_tick( dot_t* d ) override
    {
      bool was_channeling = player->channeling == this;

      proc_spell_t::last_tick( d );

      if ( d->num_ticks() >= 1)
      {
        int stacks = d->num_ticks();
        buff->trigger( 1, buff_t::DEFAULT_VALUE(), 1.0, stacks * buff->buff_duration() );
      }

      if ( was_channeling && !player->readying )
        player->schedule_ready( rng().gauss( sim->channel_lag ) );
    }

    void precombat_buff()
    {
      timespan_t time = 0_ms;

      if ( time == 0_ms )  // No global override, check for an override from an APL variable
      {
        for ( auto v : player->variables )
        {
          if ( v->name_ == "stormbound_emblem_of_dazar_precombat_cast" )
          {
            time = timespan_t::from_seconds( v->value() );
            break;
          }
        }
      }

      // Trigger the buff here as its a haste buff and will affect precombat spell cast times.
      buff->trigger( 1, buff_t::DEFAULT_VALUE(), 1.0 );

      // shared cd (other trinkets & on-use items)
      auto cdgrp = player->get_cooldown( effect->cooldown_group_name() );

      if ( time == 0_ms )  // No hardcoded override, so dynamically calculate timing via the precombat APL
      {
        time            = 2_s;  // base 2s cast
        const auto& apl = player->precombat_action_list;

        auto it = range::find( apl, use_action );
        if ( it == apl.end() )
        {
          sim->print_debug(
              "WARNING: Precombat /use_item for Stormbound Emblem of Dazar exists but not found in precombat APL!" );
          return;
        }

        cdgrp->start( 1_ms );  // tap the shared group cd so we can get accurate action_ready() checks

        // add cast time or gcd for any following precombat action
        std::for_each( it + 1, apl.end(), [ &time, this ]( action_t* a ) {
          if ( a->action_ready() )
          {
            timespan_t delta =
                std::max( std::max( a->base_execute_time.value(), a->trigger_gcd ) * a->composite_haste(), a->min_gcd );
            sim->print_debug( "PRECOMBAT: Stormbound Emblem of Dazar precast timing pushed by {} for {}", delta, a->name() );
            time += delta;

            return a->harmful;  // stop processing after first valid harmful spell
          }
          return false;
        } );
      }
      else if ( time < 2_s )  // If APL variable can't set to less than cast time
      {
        time = 2_s;
      }

      // total duration of the buff
      auto cast  = 2_s;
      auto total = buff->buff_duration() * 4;
      // actual duration of the buff you'll get in combat
      auto actual = total - time + cast;
      // cooldown on effect/trinket at start of combat
      auto cd_dur = cooldown->duration - time;
      // shared cooldown at start of combat
      auto cdgrp_dur = std::max( 0_ms, effect->cooldown_group_duration() - time );

      sim->print_debug( "PRECOMBAT: Stormbound Emblem of Dazar started {}s before combat via {}, {}s in-combat buff", time,
                        use_action ? "APL" : "OPT", actual );

      buff->extend_duration( actual - buff->remains() );

      if ( use_action )  // from the apl, so cooldowns will be started by use_item_t. adjust. we are still in precombat.
      {
        make_event( *sim, [ this, time, cdgrp ] {  // make an event so we adjust after cooldowns are started
          cooldown->adjust( -time );

          if ( use_action )
            use_action->cooldown->adjust( -time );

          cdgrp->adjust( -time );
        } );
      }
      else  // via bfa. option override, start cooldowns. we are in-combat.
      {
        cooldown->start( cd_dur );

        if ( use_action )
          use_action->cooldown->start( cd_dur );

        if ( cdgrp_dur > 0_ms )
          cdgrp->start( cdgrp_dur );
      }
    }
  };

  effect.execute_action =
      create_proc_action<stormbound_emblem_of_dazar_t>( "the_kings_unyielding_wind", effect, buff );
}

// Keeper's Seething Core
// 1292065 Driver
// 1295582 Buff
void keepers_seething_core( special_effect_t& effect )
{
  struct focus_of_ulatek_t : public stat_buff_t
  {
    double mult;

    focus_of_ulatek_t( player_t* p, std::string_view name, const special_effect_t& e )
      : stat_buff_t( p, name, e.trigger() ), mult( e.driver()->effectN( 2 ).percent() )
    {
      set_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 1 ).average( e ) );
      set_default_value( e.driver()->effectN( 1 ).average( e ) );
      add_invalidate( CACHE_HASTE );
      disable_ticking( true );
    }

    double buff_stat_stack_amount( const buff_stat_t& stat, int s ) const override
    {
      auto _amount = stat_buff_t::buff_stat_stack_amount( stat, s );

      // Stack requirement not in data. basing implementation off tooltip text.
      if ( s >= 2 )
        _amount *= 1.0 + mult;

      return _amount;
    }
  };

  effect.custom_buff = create_buff<focus_of_ulatek_t>( effect.player, "focus_of_ulatek", effect );

  new dbc_proc_callback_t( effect.player, effect );
}

// Hex Lord's Dooming Idol
// 1295884 equip driver
//  e1: int drain per stack
//  e2: on-use int per stack
// 1295885 on-use driver & buff
// 1307470 stacking int drain
void hex_lords_dooming_idol( special_effect_t& effect )
{
  if ( unique_gear::create_fallback_buffs( effect, { "hex_lords_dooming_idol", "hex_lords_doom" } ) )
    return;

  unsigned equip_id = 1295884;
  auto equip = find_special_effect( effect.player, equip_id );
  assert( equip && "Hex Lord's Dooming Idol missing equip effect" );

  auto equip_data = equip->driver();

  auto doom = create_buff<stat_buff_t>( effect.player, equip->trigger() )
    ->set_stat_from_effect_type( A_MOD_STAT, -equip_data->effectN( 1 ).average( effect ) )
    ->set_constant_behavior( buff_constant_behavior::NEVER_CONSTANT );

  equip->custom_buff = doom;

  new dbc_proc_callback_t( effect.player, *equip );

  auto use_buff = create_buff<stat_buff_t>( effect.player, "hex_lords_dooming_idol", effect.driver() )
    ->set_stat_from_effect_type( A_MOD_STAT, equip_data->effectN( 2 ).average( effect ) )
    ->set_max_stack( doom->max_stack() )
    ->set_cooldown( 0_ms );

  struct hex_lords_dooming_idol_t : public generic_proc_t
  {
    buff_t* doom;
    buff_t* use_buff;

    hex_lords_dooming_idol_t( const special_effect_t& e, buff_t* doom, buff_t* use )
      : generic_proc_t( e, "hex_lords_dooming_idol", e.driver() ), doom( doom ), use_buff( use )
    {}

    void execute() override
    {
      generic_proc_t::execute();

      if ( !doom->check() )
        return;

      use_buff->expire();
      use_buff->trigger( doom->check() );
      doom->expire();
    }
  };

  effect.disable_buff();
  effect.has_use_buff_override = true;
  effect.execute_action =
      create_proc_action<hex_lords_dooming_idol_t>( "hex_lords_dooming_idol", effect, doom, use_buff );
}

// Vashnik's Sanguine Rancor
// 1295553 Driver
// 1303479 Sanguine Rancor (stack buff)
// 1303483 Crimson Bile (aoe dmg)
// 1303484 Concentrated Bile (st dot)
void vashniks_sanguine_rancor( special_effect_t& effect )
{
  auto damage = effect.driver()->effectN( 1 ).average( effect );

  auto concentrated_bile = create_proc_action<generic_proc_t>( "concentrated_bile", effect, 1303484 );
  concentrated_bile->base_td = damage * effect.driver()->effectN( 2 ).percent()
                              * concentrated_bile->base_tick_time / concentrated_bile->dot_duration;
  concentrated_bile->base_td_multiplier *= role_mult( effect );

  auto crimson_bile = create_proc_action<generic_aoe_proc_t>( "crimson_bile", effect, 1303483 );
  crimson_bile->base_dd_min = crimson_bile->base_dd_max = damage;
  crimson_bile->base_multiplier *= role_mult( effect );
  crimson_bile->add_child( concentrated_bile );

  effect.custom_buff = create_buff<buff_t>( effect.player, effect.player->find_spell( 1303479 ) )
    ->set_expire_at_max_stack( true )
    ->set_expire_callback( [ crimson_bile, concentrated_bile ]( buff_t* b, int stacks, timespan_t ) {
      // only erupt when the buff was consumed at max stacks, not when expired during combat end
      if ( stacks < b->max_stack() )
        return;
      crimson_bile->execute_on_target( b->player->target );
      if ( crimson_bile->num_targets_hit == 1 )
        concentrated_bile->execute_on_target( b->player->target );
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// Vexhul's Everflowing Gland
// 1295833 On-use driver (1s aura, ticks every 0.2s)
// 1306785 Caustic Venom (tick damage)
// 1295832 Equip effect
//  e1: damage per tick
//  e2: damage bonus per 1% of the target's remaining health
//  e3: cooldown reduction per enemy defeated
void vexhuls_everflowing_gland( special_effect_t& effect )
{
  unsigned equip_id = 1295832;
  auto equip = find_special_effect( effect.player, equip_id );
  assert( equip && "Vexhul's Everflowing Gland missing equip effect" );

  struct caustic_venom_tick_t : public generic_proc_t
  {
    double health_bonus;

    caustic_venom_tick_t( const special_effect_t& e, const spell_data_t* equip )
      : generic_proc_t( e, "caustic_venom_tick", 1306785 ), health_bonus( 1.0 )
    {
      base_dd_min = base_dd_max = equip->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );
    }

    double composite_da_multiplier( const action_state_t* s ) const override
    {
      return generic_proc_t::composite_da_multiplier( s ) * health_bonus;
    }
  };

  struct caustic_venom_t : public generic_proc_t
  {
    caustic_venom_tick_t* venom;
    double health_mult;

    caustic_venom_t( const special_effect_t& e, const spell_data_t* equip )
      : generic_proc_t( e, "caustic_venom", e.driver() ),
        venom( debug_cast<caustic_venom_tick_t*>(
            create_proc_action<caustic_venom_tick_t>( "caustic_venom_tick", e, equip ) ) ),
        health_mult( equip->effectN( 2 ).percent() )
    {
      cooldown->duration = 0_ms;  // Handled by the special effect
      tick_action = venom;
    }

    void init() override
    {
      generic_proc_t::init();

      // the ticks are discrete casts of 1306785, so they are direct damage and not periodic
      tick_action->direct_tick = false;
    }

    void execute() override
    {
      // the health bonus is snapshot when the venom is unleashed, confirmed with in game logs
      venom->health_bonus = 1.0 + health_mult * target->health_percentage();

      generic_proc_t::execute();
    }
  };

  effect.execute_action = create_proc_action<caustic_venom_t>( "caustic_venom", effect, equip->driver() );

  auto cdr = timespan_t::from_seconds( equip->driver()->effectN( 3 ).base_value() );
  auto cd  = effect.player->get_cooldown( effect.cooldown_name() );

  effect.player->register_on_kill_callback( [ cd, cdr ]( player_t* ) { cd->adjust( -cdr ); } );
}

// Knot of Writhing Serpents
// 1293304 Driver
//  e1: aoe damage
//  e2: dot damage
// 1295690 Missile
// 1295676 Writhing Venom (aoe dmg)
// 1295679 Writhing Venom (st dot)
void knot_of_writhing_serpents( special_effect_t& effect )
{
  struct writhing_venom_t : public generic_aoe_proc_t
  {
    action_t* dot;

    writhing_venom_t( const special_effect_t& e ) : generic_aoe_proc_t( e, "writhing_venom", 1295676 )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );

      dot = create_proc_action<generic_proc_t>( "writhing_venom_dot", e, 1295679 );
      dot->base_td = e.driver()->effectN( 2 ).average( e ) * dot->base_tick_time / dot->dot_duration;
      dot->base_td_multiplier *= role_mult( e );

      add_child( dot );
    }

    void impact( action_state_t* s ) override
    {
      generic_aoe_proc_t::impact( s );

      if ( s->chain_target == 0 )
        dot->execute_on_target( s->target );
    }
  };

  auto missile = create_proc_action<generic_proc_t>( "writhing_venom_missile", effect, 1295690 );
  auto damage  = create_proc_action<writhing_venom_t>( "writhing_venom", effect );

  missile->add_child( damage );
  missile->impact_action = damage;

  effect.execute_action = missile;

  new dbc_proc_callback_t( effect.player, effect );
}

// Permafrost Essence
// 1250588 Permafrost Reservoir (driver, procs on damage taken, 8 RPPM)
// 1260316 Mark of Frost (15s, 10 stacks, crit rating per stack)
// 1260321 Permafrost Reservoir (absorb all schools, 10s)
void permafrost_essence( special_effect_t& effect )
{
  struct permafrost_essence_cb_t final : public dbc_proc_callback_t
  {
    buff_t* mark_of_frost;
    buff_t* reservoir;

    permafrost_essence_cb_t( const special_effect_t& e )
      : dbc_proc_callback_t( e.player, e ),
        mark_of_frost( create_buff<stat_buff_t>( e.player, e.player->find_spell( 1260316 ) )
          ->add_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 1 ).average( e ) ) ),
        reservoir( create_buff<absorb_buff_t>( e.player, e.player->find_spell( 1260321 ) )
          ->set_absorb_source( e.player->get_stats( "permafrost_reservoir" ) ) )
    {
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      mark_of_frost->trigger();

      bool fire_shield;
      if ( listener->midnight_opts.permafrost_essence_use_health_threshold )
      {
        fire_shield = t->health_percentage() <= effect.driver()->effectN( 2 ).base_value();
      }
      else
      {
        fire_shield = rng().roll( listener->midnight_opts.permafrost_essence_shield_proc_chance );
      }

      if ( fire_shield )
      {
        double amount = effect.driver()->effectN( 3 ).average( effect ) * mark_of_frost->check();
        mark_of_frost->expire();
        reservoir->trigger( 1, amount );
      }
    }
  };

  new permafrost_essence_cb_t( effect );
}

// 1294329 Driver
// 1296714 Buff
void ulateks_faithful( special_effect_t& effect )
{
  std::unordered_map<stat_e, buff_t*> buffs;

  double secondary_amount = effect.driver()->effectN( 1 ).average( effect );
  double tertiary_amount  = effect.driver()->effectN( 2 ).average( effect );

  create_all_stat_buffs( effect, effect.player->find_spell( 1296714 ), 0,
                         [ &buffs, secondary_amount, tertiary_amount ]( stat_e s, buff_t* b ) {
                           if ( s >= STAT_CRIT_RATING && s <= STAT_VERSATILITY_RATING )
                           {
                             dynamic_cast<stat_buff_t*>( b )->add_stat( s, secondary_amount );
                           }
                           else
                           {
                             dynamic_cast<stat_buff_t*>( b )->add_stat( s, tertiary_amount );
                           }

                           buffs[ s ] = b;
                         } );

  effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ buffs ]( const dbc_proc_callback_t* cb, auto, auto, auto ) {
        auto secondary_stat = cb->rng().range( secondary_ratings );
        auto tertiary_stat  = cb->rng().range( tertiary_ratings );
        for ( auto [ s, b ] : buffs )
        {
          if ( s == secondary_stat || s == tertiary_stat )
            b->trigger();
          else
            b->expire();
        }
      } );

  new dbc_proc_callback_t( effect.player, effect );
}

// Tattered Amani War Banner
// 1293326 Driver
// 1295725 value spell
// 1295735 Buff
// TODO: Range seems quite small, data suggests 12 yards. Need to model a probablility distribution for how long the
// buff will last. Probably do this based on a player option?
void tattered_amani_war_banner( special_effect_t& effect )
{
  struct battle_fervor_t : public stat_buff_t
  {
    bool extended;
    timespan_t extend_dur;

    battle_fervor_t( player_t* p, std::string_view name, const spell_data_t* s )
      : stat_buff_t( p, name, s ), extended( false ), extend_dur( 0_ms )
    {
      const spell_data_t* driver = p->find_spell( 1293326 );
      extend_dur = timespan_t::from_seconds( driver->effectN( 2 ).base_value() );
      // Player option should probably be related to this. change the duration based off a gaussian distribution?
      set_duration( driver->duration() );
    }

    void expire_override( int s, timespan_t d ) override
    {
      stat_buff_t::expire_override( s, d );
      extended = false;
    }

    void reset() override
    {
      stat_buff_t::reset();
      extended = false;
    }

    void extend_battle_fervor()
    {
      if ( extended )
        return;

      extended = true;
      extend_duration( extend_dur );
    }
  };

  std::unordered_map<stat_e, battle_fervor_t*> buffs;
  create_all_stat_buffs<battle_fervor_t>( effect, effect.player->find_spell( 1295735 ),
                         effect.player->find_spell( 1295725 )->effectN( 1 ).average( effect ),
                         [ &buffs ]( stat_e s, buff_t* b ) { buffs[ s ] = debug_cast<battle_fervor_t*>( b ); } );

  struct tattered_amani_war_banner_t : public generic_proc_t
  {
    std::unordered_map<stat_e, battle_fervor_t*> buffs;
    tattered_amani_war_banner_t( const special_effect_t& e, std::string_view n, const spell_data_t* s,
                                 std::unordered_map<stat_e, battle_fervor_t*> b )
      : generic_proc_t( e, n, s ), buffs( b )
    {
      cooldown->duration = 0_ms;  // Handled by the special effect
    }

    void execute() override
    {
      generic_proc_t::execute();
      buffs.at( util::highest_stat( player, secondary_ratings ) )->trigger();
    }
  };

  effect.player->register_on_kill_callback( [ buffs ]( player_t* p ) {
    if ( p->sim->event_mgr.canceled )
      return;

    for ( auto& buff : buffs )
      if ( buff.second->check() )
        buff.second->extend_battle_fervor();
  } );

  effect.execute_action =
      create_proc_action<tattered_amani_war_banner_t>( "tattered_amani_war_banner", effect, effect.driver(), buffs );
  effect.disable_buff();
  effect.has_use_buff_override = true;
}

// Sethraliss' Defiled Relic
// 1294746 On-use driver, rotten wound dot
// 1294747 Equip, value spell
//  e1: rotten wound total damage
//  e2: deepened wound damage
// 1294941 Rotten Wound self aura, rppm driver for the deepened wound proc
// 1294936 Deepened Wound, hits the enemy that procced it and does not require the wound on it
void sethraliss_defiled_relic( special_effect_t& effect )
{
  unsigned equip_id = 1294747;
  auto equip        = find_special_effect( effect.player, equip_id );
  assert( equip && "Sethraliss' Defiled Relic missing equip effect" );

  auto dot = create_proc_action<generic_proc_t>( "curse_of_the_wound", effect, effect.driver() );
  dot->base_td = equip->driver()->effectN( 1 ).average( effect ) * dot->base_tick_time / dot->dot_duration;
  dot->base_td_multiplier *= role_mult( effect );
  dot->cooldown->duration = 0_ms;  // Handled by the special effect

  auto damage = create_proc_action<generic_proc_t>( "deepened_wound", effect, 1294936 );
  damage->base_dd_min = damage->base_dd_max = equip->driver()->effectN( 2 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  dot->add_child( damage );

  // 1294941 holds the rppm of the proc it arms, which must not gate the on-use application of the aura itself
  auto buff = create_buff<buff_t>( effect.player, "rotten_wound", effect.player->find_spell( 1294941 ) )
                  ->set_rppm( RPPM_DISABLE );

  auto driver            = new special_effect_t( effect.player );
  driver->name_str       = "deepened_wound_driver";
  driver->spell_id       = buff->data().id();
  driver->execute_action = damage;
  effect.player->special_effects.push_back( driver );

  auto cb = new dbc_proc_callback_t( effect.player, *driver );
  cb->activate_with_buff( buff, true );

  effect.custom_buff    = buff;
  effect.execute_action = dot;
}

// 1291885 effect driver
// 1291894 use driver
// 1307599 aura trigger
// 1307578 absorb
void soulcoiler_ritual_vessel( special_effect_t& effect )
{
  struct fractional_absorb_t : public absorb_buff_t
  {
    double absorb_fraction;

    fractional_absorb_t( actor_pair_t q, std::string_view name, const spell_data_t* spell,
                         const item_t* item = nullptr )
      : absorb_buff_t( q, name, spell, item ), absorb_fraction( 1.0 )
    {
    }

    fractional_absorb_t( player_t* target, player_t* source, std::string_view name, const spell_data_t* spell,
                         const item_t* item = nullptr )
      : fractional_absorb_t( { target, source }, name, spell, item )
    {
    }

    double consume( double amount, action_state_t* state = nullptr ) override
    {
      return absorb_buff_t::consume( amount * absorb_fraction, state );
    }

    absorb_buff_t* set_absorb_fraction( double fraction )
    {
      absorb_fraction = fraction;
      return this;
    }
  };

  struct soulcoiler_ritual_vessel_t : public proc_heal_t
  {
    target_specific_t<absorb_buff_t> absorb_buffs;
    const spell_data_t* absorb_spell;
    double absorb_amount;
    mutable target_cache_t absorb_target_cache;

    soulcoiler_ritual_vessel_t( const special_effect_t& effect, const spell_data_t* absorb_spell )
      : proc_heal_t( "soulcoiler_ritual_vessel", effect.player, effect.driver() ),
        absorb_buffs{ false },
        absorb_spell( absorb_spell ),
        absorb_amount( 0 ),
        absorb_target_cache()
    {
      auto equip = find_special_effect( effect.player, 1291885 );
      assert( equip && "Soulcoiler Ritual Vessel missing equip effect" );

      absorb_amount = equip->driver()->effectN( 1 ).average( effect.item );
      absorb_amount *= role_mult( effect );

      channeled = tick_zero = true;
      harmful   = false;

      target = player;
    }

    absorb_buff_t* get_buff( player_t* t )
    {
      if ( absorb_buffs[ t ] )
        return absorb_buffs[ t ];

      auto buff = make_buff<fractional_absorb_t>( t, player, "soulcoil_barrier", absorb_spell )
                      ->set_absorb_fraction( absorb_spell->effectN( 2 ).percent() )
                      ->set_absorb_source( player->get_stats( "soulcoiler_ritual_vessel", this ) );

      absorb_buffs[ t ] = buff;

      return buff;
    }

    void reset() override
    {
      proc_heal_t::reset();
      absorb_target_cache.is_valid = false;
    }

    void activate() override
    {
      proc_heal_t::activate();

      sim->healing_no_pet_list.register_callback( [ this ]( player_t* ) { absorb_target_cache.is_valid = false; } );
    }

    size_t absorb_available_targets( std::vector<player_t*>& target_list ) const
    {
      target_list.clear();

      for ( const auto& t : sim->healing_no_pet_list )
      {
        if ( !t->is_sleeping() )
          target_list.push_back( t );
      }

      return target_list.size();
    }

    std::vector<player_t*>& absorb_target_list() const
    {
      if ( !absorb_target_cache.is_valid )
      {
        absorb_available_targets( absorb_target_cache.list );
        absorb_target_cache.is_valid = true;
      }

      return absorb_target_cache.list;
    }

    void execute() override
    {
      proc_heal_t::execute();

      // cancel the player-ready event triggered by use_item_t
      event_t::cancel( player->readying );

      // prevent auto attacks while channeling
      player->reset_auto_attacks( composite_dot_duration( execute_state ) );
    }

    void tick( dot_t* d ) override
    {
      proc_heal_t::tick( d );

      auto& tl = absorb_target_list();

      if ( tl.size() > 0 )
      {
        rng().shuffle( tl.begin(), tl.end() );

        auto target = tl.begin();
        while ( next( target ) < tl.end() && get_buff( *target )->check() )
        {
          target = next( target );
        }

        get_buff( *target )->trigger( -1, absorb_amount );
      }
    }

    void last_tick( dot_t* d ) override
    {
      // cache first since last_tick() will null out player->channeling
      bool was_channeling = player->channeling == this;

      proc_heal_t::last_tick( d );

      // restart the player since the player-ready from use_item_t was canceled
      if ( was_channeling && !player->readying )
        player->schedule_ready( rng().gauss( sim->channel_lag ) );
    }
  };

  effect.execute_action = create_proc_action<soulcoiler_ritual_vessel_t>( "soulcoiler_ritual_vessel", effect,
                                                                          effect.player->find_spell( 1307578 ) );
}

// 1306743 use driver
// 1296883 equip driver
// 1294327 use damage
// 1296888 repeat damage
// 1296890 repeat buff
// 1306744 repeat driver
void ophidian_bone_whistle( special_effect_t& effect )
{
  struct ophidian_bone_whistle_t : public generic_proc_t
  {
    action_t* damage;
    action_t* repeat;
    buff_t* buff;
    timespan_t damage_delay;
    timespan_t repeat_delay;

    ophidian_bone_whistle_t( const special_effect_t& e ) : generic_proc_t( e, "ophidian_bone_whistle", e.driver() )
    {
      unsigned equip_id = 1296883;
      auto equip = find_special_effect( e.player, equip_id );
      assert( equip && "Ophidian Bone Whistle missing equip effect" );

      // setup on-use damage
      damage = create_proc_action<generic_aoe_proc_t>( "ophidian_bone_whistle_damage", e, e.trigger() );
      damage->base_dd_min = damage->base_dd_max = equip->driver()->effectN( 1 ).average( e );
      damage->base_multiplier *= role_mult( e );
      damage->base_execute_time = timespan_t::from_millis( e.driver()->effectN( 1 ).misc_value1() );
      damage->dual = true;
      damage->stats = stats;

      damage_delay = timespan_t::from_millis( e.driver()->effectN( 1 ).misc_value1() );

      // setup repeat damage
      auto s_repeat_buff = e.player->find_spell( 1296890 );
      auto s_repeat_driver = s_repeat_buff->effectN( 1 ).trigger();
      auto s_repeat = s_repeat_driver->effectN( 1 ).trigger();

      repeat = create_proc_action<generic_aoe_proc_t>( "ophidian_bone_whistle_repeat", e, s_repeat );
      repeat->base_dd_min = repeat->base_dd_max = equip->driver()->effectN( 1 ).average( e );
      repeat->base_multiplier *= role_mult( e.player, s_repeat_buff );
      repeat->base_execute_time = timespan_t::from_millis( s_repeat_driver->effectN( 1 ).misc_value1() );
      repeat->name_str_reporting = "Repeat";
      add_child( repeat );

      repeat_delay = timespan_t::from_millis( s_repeat_driver->effectN( 1 ).misc_value1() );

      // setup repeat buff + cb
      buff = create_buff<buff_t>( e.player, s_repeat_buff );

      auto repeat_eff = new special_effect_t( e.player );
      repeat_eff->name_str = "ophidian_bone_whistle_repeat";
      repeat_eff->spell_id = s_repeat_buff->id();
      repeat_eff->execute_action = repeat;
      e.player->special_effects.push_back( repeat_eff );

      auto repeat_cb = new dbc_proc_callback_t( e.player, *repeat_eff );
      repeat_cb->activate_with_buff( buff );

      // proc is guaranteed on next spell, so we can use register_callback_trigger_function to expire the buff
      e.player->callbacks.register_callback_trigger_function(
        repeat_eff->spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
        [ this ]( [[maybe_unused]] dbc_proc_callback_t* cb, const auto&, auto, auto, auto ) {
          assert( cb->proc_chance >= 1.0 && buff->check() );
          buff->expire();
          return true;
        } );

      // TODO: is this cast at the target's location? does this need to be set up as ground_aoe?
      e.player->callbacks.register_callback_execute_function(
        repeat_eff->spell_id, [ this ]( auto, auto, player_t* t, auto ) {
          assert( !buff->check() );
          repeat->set_target( t );
          make_event( *sim, repeat_delay, [ this ] { repeat->execute(); } );
        } );
    }

    void execute() override
    {
      generic_proc_t::execute();

      damage->set_target( target );
      make_event( *sim, damage_delay, [ this ] { damage->execute(); } );

      assert( cooldown && cooldown->down() );
      make_event( *sim, cooldown->remains(), [ this ] { buff->trigger(); } );
    }
  };

  effect.execute_action = create_proc_action<ophidian_bone_whistle_t>( "ophidian_bone_whistle", effect );
}

// Sszorak's Ferocity
// 1295617 driver (e1: ravage, e2: mutilate, e3: tempest total, e4: killer instincts icd)
// 1307332 Ravage (single target damage)
// 1307333 Mutilate (frontal cone damage)
// 1307324 Tempest (aoe dot)
// 1307356 killing blow driver
// 1307361 Killer Instincts buff
void sszoraks_ferocity( special_effect_t& effect )
{
  auto ravage = create_proc_action<generic_proc_t>( "sszoraks_ravage", effect, 1307332 );
  ravage->base_dd_min = ravage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  ravage->base_multiplier *= role_mult( effect );
  ravage->name_str_reporting = "Ravage";

  auto mutilate = create_proc_action<generic_aoe_proc_t>( "sszoraks_mutilate", effect, 1307333 );
  mutilate->base_dd_min = mutilate->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
  mutilate->base_multiplier *= role_mult( effect );
  mutilate->name_str_reporting = "Mutilate";

  // no aoe scaling, unlike mutilate
  auto tempest = create_proc_action<generic_aoe_proc_t>( "sszoraks_tempest", effect, 1307324, false );
  auto tempest_ticks = as<unsigned>( tempest->dot_duration / tempest->base_tick_time ) + tempest->tick_on_application;
  tempest->base_td = effect.driver()->effectN( 3 ).average( effect ) / tempest_ticks;
  tempest->base_td_multiplier *= role_mult( effect );
  tempest->split_aoe_damage = false;
  tempest->name_str_reporting = "Tempest";

  // in-game testing shows ravage on 1 target, mutilate on 2-5 and tempest on 6+
  auto follow_up = [ ravage, mutilate, tempest ]( player_t* target ) {
    auto targets = ravage->sim->target_non_sleeping_list.size();
    if ( targets <= 1 )
      ravage->execute_on_target( target );
    else if ( targets <= 5 )
      mutilate->execute_on_target( target );
    else
      tempest->execute_on_target( target );
  };

  effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ follow_up ]( dbc_proc_callback_t*, const spell_data_t*, player_t* t, action_state_t* ) {
        follow_up( t );
      } );

  new dbc_proc_callback_t( effect.player, effect );

  // defeating an enemy guarantees the follow-up on your next attack, once per 10s
  auto killer_instincts = create_buff<buff_t>( effect.player, effect.player->find_spell( 1307361 ) )
    ->set_cooldown( effect.player->find_spell( 1307356 )->internal_cooldown() );

  effect.player->register_on_kill_callback( [ p = effect.player, killer_instincts ]( player_t* ) {
    if ( !p->sim->event_mgr.canceled )
      killer_instincts->trigger();
  } );

  auto ki_proc = new special_effect_t( effect.player );
  ki_proc->name_str = "killer_instincts";
  ki_proc->spell_id = 1307361;
  effect.player->special_effects.push_back( ki_proc );

  effect.player->callbacks.register_callback_execute_function(
      ki_proc->spell_id,
      [ follow_up, killer_instincts ]( dbc_proc_callback_t*, const spell_data_t*, player_t* t, action_state_t* ) {
        if ( !killer_instincts->up() )
          return;

        killer_instincts->expire();
        follow_up( t );
      } );

  auto ki_cb = new dbc_proc_callback_t( effect.player, *ki_proc );
  ki_cb->activate_with_buff( killer_instincts );
}

// twisted horror's tendril
// 1310404 driver
// 1310446 new target driver
// 1310414 buff
void twisted_horrors_tendril( special_effect_t& effect )
{
  auto new_target_id = 1310446;
  auto new_target = find_special_effect( effect.player, new_target_id );
  assert( new_target && "Twisted Horror's Tendril missing new target driver" );

  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1310414 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );

  auto eff2 = new special_effect_t( effect.player );
  eff2->name_str = "twisted_horrors_tendril_new_target";
  eff2->spell_id = new_target->spell_id;
  effect.player->special_effects.push_back( eff2 );

  struct twisted_horrors_tendrils_new_target_cb_t : public dbc_proc_callback_t
  {
    std::vector<int> _targets;
    buff_t* _buff;

    twisted_horrors_tendrils_new_target_cb_t( const special_effect_t& e, buff_t* b )
      : dbc_proc_callback_t( e.player, e ), _buff( b )
    {}

    void reset() override
    {
      _targets.clear();
    }

    void trigger( const proc_data_t& pd, player_t* t, action_state_t* s, proc_trigger_type_e type ) override
    {
      if ( !range::contains( _targets, t->actor_spawn_index ) )
        dbc_proc_callback_t::trigger( pd, t, s, type );
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      listener->sim->print_debug( "{} triggering on new target {} ({}) for Twisted Horror's Tendril.", *listener, *t,
                                  t->actor_spawn_index );
      _targets.push_back( t->actor_spawn_index );
      // 3 stacks is hard coded based on tooltip
      _buff->trigger( 3 );
    }
  };

  new twisted_horrors_tendrils_new_target_cb_t( *eff2, buff );
}

// Idol of the Howling Nexus
// 1295643 Driver
// 1295649 Bolstering Gale buff
// 1306822 Imminent Gale no-avoidance timer
// 1306823 Recovering Winds 60s ICD
void idol_of_the_howling_nexus( special_effect_t& effect )
{
  // Bolstering Gale: 12s, primary stat (Str/Agi) + run speed
  auto bolstering_gale = create_buff<stat_buff_t>( effect.player, effect.trigger() );
  bolstering_gale->set_stat_from_effect(
                      effect.player->convert_hybrid_stat( STAT_STR_AGI ) == STAT_STRENGTH ? 2 : 1,
                      effect.driver()->effectN( 1 ).average( effect ) )
    ->add_stat_from_effect( 3, effect.driver()->effectN( 2 ).average( effect ) );

  // Recovering Winds: 60s ICD gating the Imminent Gale force proc
  auto recovering_winds = make_buff<buff_t>( effect.player, "recovering_winds", effect.player->find_spell( 1306823 ) );

  // Imminent Gale: 15s no-avoidance timer. Armed at combat start and re-armed
  // when Recovering Winds expires. Each dodge/parry/block refreshes it. If it
  // expires naturally (no avoid for 15s), force-proc Bolstering Gale and start
  // the 60s Recovering Winds ICD.
  struct imminent_gale_t : public buff_t
  {
    buff_t* bolstering;
    buff_t* recovering;

    imminent_gale_t( player_t* p, const spell_data_t* s, buff_t* b, buff_t* r )
      : buff_t( p, "imminent_gale", s ), bolstering( b ), recovering( r )
    {}

    void expire_override( int expiration_stacks, timespan_t remaining_duration ) override
    {
      buff_t::expire_override( expiration_stacks, remaining_duration );

      // Only force-proc on natural expiry, not on combat-end/buff reset
      if ( remaining_duration == timespan_t::zero() )
      {
        sim->print_debug( "{} Imminent Gale expired naturally, forcing Bolstering Gale.", *player );
        bolstering->trigger();
        recovering->trigger();
      }
    }
  };

  auto imminent_gale = make_buff<imminent_gale_t>( effect.player, effect.player->find_spell( 1306822 ),
                                                   bolstering_gale, recovering_winds );

  // Re-arm the no-avoidance timer once the 60s ICD expires (guard against reset expiry)
  recovering_winds->set_expire_callback( [ imminent_gale ]( buff_t*, int, timespan_t remaining_duration ) {
    if ( remaining_duration == timespan_t::zero() )
      imminent_gale->trigger();
  } );

  effect.custom_buff = bolstering_gale;

  struct idol_of_the_howling_nexus_cb_t : public dbc_proc_callback_t
  {
    buff_t* bolstering;
    buff_t* imminent_gale;
    bool dungeon;

    idol_of_the_howling_nexus_cb_t( const special_effect_t& e, buff_t* b, buff_t* ig )
      : dbc_proc_callback_t( e.player, e ),
        bolstering( b ),
        imminent_gale( ig ),
        dungeon( e.player->sim->fight_style == FIGHT_STYLE_DUNGEON_SLICE ||
                 e.player->sim->fight_style == FIGHT_STYLE_DUNGEON_ROUTE )
    {}

    void trigger( const proc_data_t& data, player_t* t, action_state_t* s, proc_trigger_type_e type ) override
    {
      // Dungeon sims do not reliably melee the tank, so roll the tank's
      // block/dodge/parry chance directly on its outgoing melee abilities to
      // model avoidance-based procs at the tank spec's expected rate.
      if ( dungeon )
      {
        if ( !( rng().roll( listener->cache.block() ) || rng().roll( listener->cache.dodge() ) ||
                rng().roll( listener->cache.parry() ) ) )
        {
          return;
        }
      }
      // Raid sims resolve the tank's avoidance on incoming swings; only proc on
      // dodge/parry/block results. Blocks land as hits with a block result.
      else if ( s->result != result_e::RESULT_DODGE && s->result != result_e::RESULT_PARRY &&
                s->block_result != block_result_e::BLOCK_RESULT_BLOCKED &&
                s->block_result != block_result_e::BLOCK_RESULT_CRIT_BLOCKED )
      {
        return;
      }

      // Refreshing the no-avoidance timer only while it is active (i.e. not during the 60s ICD)
      if ( imminent_gale->check() )
        imminent_gale->trigger();

      dbc_proc_callback_t::trigger( data, t, s, type );
    }
  };

  // Arm the no-avoidance timer at combat start
  effect.player->register_precombat_begin( imminent_gale );

  // Dungeon sims don't melee the tank, so proc on the tank's outgoing melee
  // abilities and roll its block/dodge/parry chance directly in the callback.
  if ( effect.player->sim->fight_style == FIGHT_STYLE_DUNGEON_SLICE ||
       effect.player->sim->fight_style == FIGHT_STYLE_DUNGEON_ROUTE )
  {
    effect.proc_flags_  = PF_MELEE_ABILITY;
    effect.proc_flags2_ = PF2_LANDED;
  }
  else
  {
    effect.proc_flags_  = PF_ALL_DAMAGE_TAKEN;
    effect.proc_flags2_ = PF2_ALL_HIT | PF2_DODGE | PF2_PARRY | PF2_MISS;
  }

  new idol_of_the_howling_nexus_cb_t( effect, bolstering_gale, imminent_gale );
}

// Coiled Fangstone
// 1293311 on-use driver (e1: trigger bite w/ 250ms delay, e2: bite count, e3: per-bite damage ramp)
// 1295535 Envenomed Bite damage
// 1295491 per-bite damage value
void coiled_fangstone( special_effect_t& effect )
{
  struct envenomed_bite_t : public generic_aoe_proc_t
  {
    double ramp;
    unsigned bite_index = 0;

    envenomed_bite_t( const special_effect_t& e )
      : generic_aoe_proc_t( e, "envenomed_bite", e.trigger(), false ), ramp( e.driver()->effectN( 3 ).percent() )
    {
      base_dd_min = base_dd_max = e.player->find_spell( 1295491 )->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );
      // split and scaling handled in composite_aoe_multiplier override
      split_aoe_damage = false;
    }

    // Damage is split and scaled as if the primary target were hit twice, i.e. the usual split + 30%
    // per additional target formula evaluated for n_targets + 1. This means single target damage, deals
    // significantly reduced dmg compared to the tooltip.
    double composite_aoe_multiplier( const action_state_t* s ) const override
    {
      auto n = s->n_targets + 1;

      return generic_aoe_proc_t::composite_aoe_multiplier( s )
              * ( 1.0 + 0.3 * std::min( n - 1, max_scaling_targets ) ) / n;
    }

    // Each bite deals 10% more damage than the first (1.0/1.1/1.2), but the third bite only applies
    // its bonus to the first target hit; all other targets take unmodified damage.
    double composite_da_multiplier( const action_state_t* s ) const override
    {
      double m = generic_aoe_proc_t::composite_da_multiplier( s );

      if ( bite_index < 2 || s->chain_target == 0 )
        m *= 1.0 + ramp * bite_index;

      return m;
    }
  };

  struct coiled_fangstone_t : public generic_proc_t
  {
    envenomed_bite_t* bite;
    timespan_t first_delay;
    timespan_t bite_interval;
    unsigned bites;

    coiled_fangstone_t( const special_effect_t& e )
      : generic_proc_t( e, "coiled_fangstone", e.driver() ),
        first_delay( timespan_t::from_millis( e.driver()->effectN( 1 ).misc_value1() ) ),
        bite_interval( 400_ms ),  // not in spell data, taken from logs
        bites( as<unsigned>( e.driver()->effectN( 2 ).base_value() ) )
    {
      bite = debug_cast<envenomed_bite_t*>( create_proc_action<envenomed_bite_t>( "envenomed_bite", e ) );
      add_child( bite );
    }

    void execute() override
    {
      generic_proc_t::execute();

      for ( unsigned i = 0; i < bites; i++ )
      {
        make_event( *sim, first_delay + i * bite_interval, [ this, i, t = target ] {
          if ( t->is_sleeping() )
            return;

          bite->bite_index = i;
          bite->execute_on_target( t );
        } );
      }
    }
  };

  effect.execute_action = create_proc_action<coiled_fangstone_t>( "coiled_fangstone", effect );
}

// 1319397 Everything???
// TODO: is this 50/50 primary/secondary? or 1 in 5 for each stat? 
void experimental_azerite_infuser( special_effect_t& effect )
{
  std::unordered_map<stat_e, buff_t*> buffs;
  std::vector<stat_e> available_ratings;

  create_all_stat_buffs( effect, effect.driver(), 0.0, [ &buffs, &available_ratings, effect ]( stat_e s, buff_t* b ) {
    b->set_cooldown( 0_ms );  // Handled by the special effect
    b->set_rppm( RPPM_DISABLE );  // Handled by the special effect
      buffs[ s ] = b;
      available_ratings.emplace_back( s );
  } );

  auto primary      = effect.player->convert_hybrid_stat( STAT_STR_AGI );
  auto primary_name = primary == STAT_STRENGTH ? "Strength" : "Agility";
  auto primary_idx  = primary == STAT_STRENGTH ? 1 : 2;
  auto primary_buff =
      create_buff<stat_buff_t>( effect.player, fmt::format( "unstable_infusion_{}", primary_name ), effect.driver() )
          ->set_stat_from_effect( primary_idx, effect.driver()->effectN( primary_idx ).average( effect ) )
          ->set_cooldown( 0_ms )
          ->set_rppm( RPPM_DISABLE )
          ->set_name_reporting( primary_name );

  buffs[ primary ] = primary_buff;
  available_ratings.emplace_back( primary );

  struct unstable_infusion_proxy_t : public generic_proc_t
  {
    std::unordered_map<stat_e, buff_t*> buffs;
    std::vector<stat_e> available_ratings;
    unstable_infusion_proxy_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> buffs,
                               std::vector<stat_e> ratings )
      : generic_proc_t( e, "unstable_infusion_proxy", e.driver() ), buffs( std::move( buffs ) ), available_ratings( std::move( ratings ) )
    {
      cooldown->duration = 0_ms;  // Handled by the special effect
    }

    void execute() override
    {
      generic_proc_t::execute();

      buffs.at( rng().range( available_ratings ) )->trigger();
    }
  };

  struct unstable_infusion_cb_t : public dbc_proc_callback_t
  {
    std::unordered_map<stat_e, buff_t*> buffs;
    std::vector<stat_e> available_ratings;
    unstable_infusion_cb_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> buffs,
                            std::vector<stat_e> ratings )
      : dbc_proc_callback_t( e.player, e ), buffs( std::move( buffs ) ), available_ratings( std::move( ratings ) )
    {
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      stat_e chosen_stat = rng().range( available_ratings );

      timespan_t remaining_duration = 0_s;

      for ( stat_e stat : available_ratings )
      {
        auto buff = buffs.at( stat );
        if ( buff->check() && stat != chosen_stat )
        {
          remaining_duration = buff->remains();
          buff->expire();
        }
      }

      if ( remaining_duration > 0_s )
        buffs.at( chosen_stat )->trigger( remaining_duration );
    }
  };

  auto buff_rppm = new special_effect_t( effect.player );
  buff_rppm->name_str = "unstable_infusion_swap";
  buff_rppm->spell_id = effect.driver()->id();
  buff_rppm->cooldown_ = 0_ms; // Handled by the use effect
  buff_rppm->cooldown_category_ = 0; // Handled by the use effect
  buff_rppm->proc_flags2_       = PF2_ALL_HIT;
  effect.player->special_effects.push_back( buff_rppm );

  auto buff_cb = new unstable_infusion_cb_t( *buff_rppm, buffs, available_ratings );
  buff_cb->initialize();
  buff_cb->activate();

  effect.execute_action = create_proc_action<unstable_infusion_proxy_t>( "unstable_infusion_proxy", effect, buffs, available_ratings );
  effect.disable_buff();
}

// 1319731 Driver
// 1328290 Player Buff
// 1328274 Pet Auto
// 1328230 Pet Summon
// 1328270 Pet Aura
void scyphozoan_proliferator( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1328290 ) )
                  ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 2 ).average( effect ) )
                  ->set_refresh_behavior( buff_refresh_behavior::DISABLED );

  struct proliferated_double_pet_t : public unique_gear_pet_t
  {
    struct devour_essence_t : public spell_t
    {
      devour_essence_t( proliferated_double_pet_t* p, const special_effect_t& e, const spell_data_t* s, action_t* a )
        : spell_t( "devour_essence", p, s )
      {
        auto proxy = a;
        auto it    = range::find( proxy->child_action, data().id(), &action_t::id );
        if ( it != proxy->child_action.end() )
          stats = ( *it )->stats;
        else
          proxy->add_child( this );

        background = true;
        repeating  = true;
        base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
      }

      void schedule_execute( action_state_t* state ) override
      {
        spell_t::schedule_execute( state );
        // This pet uses a background repeating event with a ready type of READY_TRIGGER. Without constantly re-updating
        // the started waiting trigger_ready would never function.
        player->started_waiting = sim->current_time();
      }

      void impact( action_state_t* s ) override
      {
        spell_t::impact( s );
        debug_cast<proliferated_double_pet_t*>( player )->player_buff->trigger();
      }

      timespan_t execute_time() const override
      {
        // Unhasted, and they seem to afk about half a second between casts
        return base_execute_time + rng().range( 400_ms, 600_ms );
      }
    };

    proliferated_double_pet_t( const special_effect_t& e, action_t* parent = nullptr )
      : unique_gear_pet_t( "proliferated_double", e, &parent->data() )
    {
      use_auto_attack = false;
      parent_action   = parent;
      player_buff     = buff_t::find( e.player, "stolen_essence" );
    }

    void create_actions() override
    {
      unique_gear_pet_t::create_actions();
      devour_essence = new devour_essence_t( this, effect, find_spell( 1328274 ), parent_action );
    }

    void acquire_target( retarget_source event, player_t* context ) override
    {
      if ( devour_essence->execute_event && devour_essence->target->is_sleeping() )
      {
        event_t::cancel( devour_essence->execute_event );
        started_waiting = sim->current_time();
      }

      unique_gear_pet_t::acquire_target( event, context );

      if ( !devour_essence->execute_event )
        trigger_ready();
    }

    resource_e primary_resource() const override
    {
      return RESOURCE_NONE;
    }

    void reschedule_double()
    {
      // Have to check the presecnce of a devour_essence->execute_event because this acts as our "executing" due to
      // using a background repeating action. We do not wish to have multiple of these.
      if ( executing || devour_essence->execute_event || buffs.movement->check() || buffs.stunned->check() )
        return;

      devour_essence->set_target( owner->target );
      devour_essence->schedule_execute( nullptr );
    }

    void arise() override
    {
      unique_gear_pet_t::arise();
      reschedule_double();
    }

    void schedule_ready( timespan_t /* delta_time */, bool /* waiting */ ) override
    {
      reschedule_double();
    }

  private:
    devour_essence_t* devour_essence;
    buff_t* player_buff;
  };

  struct scyphozoan_proliferator_t : public generic_proc_t
  {
    spawner::pet_spawner_t<proliferated_double_pet_t> proliferated_double;

    scyphozoan_proliferator_t( const special_effect_t& e )
      : generic_proc_t( e, "scyphozoan_proliferator", e.player->find_spell( 1328230 ) ),
        proliferated_double( "proliferated_double", e.player )
    {
      proliferated_double.set_creation_callback(
          [ &e, this ]( player_t* ) { return new proliferated_double_pet_t( e, this ); } );
      proliferated_double.set_default_duration( data().duration() );
    }

    void execute() override
    {
      generic_proc_t::execute();
      proliferated_double.spawn();
    }
  };

  effect.execute_action = create_proc_action<scyphozoan_proliferator_t>( "scyphozoan_proliferator", effect );
  new dbc_proc_callback_t( effect.player, effect );
}

// 1326533 Effect Driver
// 1319385 Use Driver & Debuff
// 1326645 Stat Buff
void enigmatic_constellation_carver( special_effect_t& effect )
{
  unsigned equip_id = 1326533;
  unsigned buff_id  = 1326645;
  auto equip        = find_special_effect( effect.player, equip_id );
  assert( equip && "Enigmatic Constellation Carver missing equip effect" );

  auto stats       = equip->driver()->effectN( 1 ).average( effect );
  auto extra_stats = equip->driver()->effectN( 2 ).average( effect );

  auto buff_spell = effect.player->find_spell( buff_id );
    
  struct enigmatic_constellation_carver_t : public generic_proc_t
  {
    stat_buff_t* player_buff;
    double base_haste;
    double extra_haste;
    enigmatic_constellation_carver_t( const special_effect_t& e, stat_buff_t* buff, double base_stats, double extra_stats )
      : generic_proc_t( e, "enigmatic_constellation_carver", e.driver() ),
        player_buff( buff ),
        base_haste( base_stats ),
        extra_haste( extra_stats )
    {
      target_debuff = e.driver();
    }

    buff_t* create_debuff( player_t* t ) override
    {
      if ( auto debuff = buff_t::find( t, "enigmatic_constellation_carver", player ) )
        return debuff;

      auto buff = make_buff( actor_pair_t( t, player ), "enigmatic_constellation_carver", target_debuff )
                      ->set_expire_at_max_stack( true )
                      ->set_stack_change_callback( [ this ]( buff_t* b, int old, int ) {
                        if ( old == b->max_stack() )
                        {
                          if ( player_buff->check() && player_buff->stats.size() > 0 )
                          {
                            player_buff->stats[ 0 ].amount += extra_haste;
                            player_buff->update_player_buff_stat( player_buff->stats[ 0 ], player_buff->stack() );
                          }
                        }
                      } )
                      ->set_cooldown( 0_s );

      auto proc          = new special_effect_t( t );
      proc->name_str     = "enigmatic_constellation_carver_debuff";
      proc->spell_id     = data().id();
      proc->proc_flags2_ = PF2_ALL_HIT;
      proc->custom_buff  = buff;
      proc->cooldown_    = 0_ms;
      t->special_effects.push_back( proc );

      auto damage_cb = new dbc_proc_callback_t( t, *proc );
      damage_cb->activate_with_buff( buff, true );

      return buff;
    }

    void impact( action_state_t* s ) override
    {
      proc_spell_t::impact( s );
      get_debuff( s->target )->trigger();
    }

    void execute() override
    {
      generic_proc_t::execute();
      
      player_buff->expire();
      player_buff->stats[ 0 ].amount = base_haste;
      player_buff->trigger();
    }
  };

  auto buff = create_buff<stat_buff_t>( effect.player, buff_spell )->set_stat_from_effect_type( A_MOD_RATING, stats );
  effect.execute_action = new enigmatic_constellation_carver_t( effect, buff, stats, extra_stats );
}

// 1319363 Effect Driver
// 1326770 Stacking Stat Buff
// 1326778 Stacked Stat Buff
void harbingers_eclipsing_onyx( special_effect_t& effect )
{
  auto stats = effect.driver()->effectN( 1 ).average( effect );
  auto procced_stats =
      effect.driver()->effectN( 1 ).average( effect ) * 6 + effect.driver()->effectN( 2 ).average( effect );

  auto stacking_buff_spell = effect.player->find_spell( 1326770 );
  auto stacked_buff_spell  = effect.player->find_spell( 1326778 );

  auto stacked_buff = create_buff<stat_buff_t>( effect.player, "void_infusion_trinket", stacked_buff_spell )
                          ->set_stat_from_effect_type( A_MOD_STAT, procced_stats );

  auto stacking_buff = create_buff<stat_buff_t>( effect.player, stacking_buff_spell )
                           ->set_stat_from_effect_type( A_MOD_STAT, stats )
                           ->set_expire_at_max_stack( true )
                           ->add_stack_change_callback( [ stacked_buff ]( buff_t* b, int old, int ) {
                             if ( old == b->max_stack() )
                             {
                               stacked_buff->trigger();
                             }
                           } );

  effect.custom_buff = stacking_buff;

  auto cb = new dbc_proc_callback_t( effect.player, effect );
  cb->deactivate_with_buff( stacked_buff );
}


// 1319363 Effect Driver
// 1312060 Use Driver & Debuff
// 1318859 Stacking Stat Buff
void flickering_azerite_corestone( special_effect_t& effect )
{
  unsigned equip_id = 1312057;
  unsigned buff_id  = 1318859;
  auto equip        = find_special_effect( effect.player, equip_id );
  assert( equip && "Flickering Azerite Corestone missing equip effect" );

  auto stats = equip->driver()->effectN( 1 ).average( effect );
  auto stacking_buff_spell = effect.player->find_spell( buff_id );

  auto stacking_buff = create_buff<stat_buff_t>( effect.player, stacking_buff_spell )
                           ->set_stat_from_effect_type( A_MOD_STAT, stats )
                           ->set_constant_behavior( buff_constant_behavior::NEVER_CONSTANT )
                           ->set_period( effect.driver()->effectN( 1 ).period() );

  effect.custom_buff = stacking_buff;
}

// Worldsong Emitter
// 1319600 Driver
// 1323882 Area Trigger
// 1323899 Stat Buff
void worldsong_emitter( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1323899 ) )
                  ->set_stat_from_effect_type( A_MOD_STAT, effect.driver()->effectN( 1 ).average( effect ) )
                  ->set_stack_behavior( buff_stack_behavior::ASYNCHRONOUS )
                  ->set_refresh_behavior( buff_refresh_behavior::DISABLED )
                  ->set_duration( effect.trigger()->duration() )
                  ->disable_ticking( true );

  struct worldsong_emitter_t : public dbc_proc_callback_t
  {
    buff_t* buff;
    timespan_t base_duration;
    worldsong_emitter_t( const special_effect_t& e, buff_t* b )
      : dbc_proc_callback_t( e.player, e ), buff( b ), base_duration( e.trigger()->duration() )
    {
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      timespan_t rng_duration = rng().gauss_ab( base_duration * listener->midnight_opts.worldsong_emitter_uptime,
                                                base_duration * 0.15, 100_ms, base_duration );
      // Trinket checks every 1s if youre still in range of crystals, make sure the buff expires at the next check.
      timespan_t duration = std::ceil( rng_duration.total_seconds() ) * 1_s;
      buff->trigger( duration );
    }
  };

  new worldsong_emitter_t( effect, buff );
}

// 1327566 use, 1319472 values, 1327596 damage, 1327671 primary stat
void prism_of_the_endless_cosmos( special_effect_t& effect )
{
  struct prism_t : public generic_aoe_proc_t
  {
    buff_t* lingering_power;
    unsigned stat_target_limit;

    prism_t( const special_effect_t& e )
      : generic_aoe_proc_t( e, "prism_of_the_endless_cosmos", 1327596, false ),
        lingering_power( create_buff<stat_buff_t>( e.player, e.player->find_spell( 1327671 ) )
                          ->add_stat( e.stat, e.player->find_spell( 1319472 )->effectN( 2 ).average( e ) ) ),
        stat_target_limit( as<unsigned>( e.player->find_spell( 1319472 )->effectN( 4 ).base_value() ) )
    {
      base_td = e.player->find_spell( 1319472 )->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );
      base_execute_time = e.driver()->cast_time();
      split_aoe_damage = false;
    }

    void impact( action_state_t* s ) override
    {
      generic_aoe_proc_t::impact( s );
      // Model the orb striking the targets in range at the time of the cast.
      if ( s->chain_target == 0 && s->n_targets <= stat_target_limit )
        lingering_power->trigger();
    }
  };

  effect.disable_buff();  // Only the orb's impact can grant Lingering Power.
  effect.stat = effect.player->convert_hybrid_stat( STAT_STR_AGI_INT );
  auto prism = debug_cast<prism_t*>( create_proc_action<prism_t>( "prism_of_the_endless_cosmos", effect ) );
  effect.execute_action = prism;
  effect.buff_list.push_back( prism->lingering_power );
}


// 1319405 equip driver, 1321195 mode toggle
// 1324177 -> 1324165 focused beam, 1324191 -> 1324190 arcane forgeblast
void prototype_pocket_forge( special_effect_t& effect )
{
  auto p = effect.player;
  const bool aoe = p->midnight_opts.prototype_pocket_forge_aoe;
  // Approximate the drone's firing position with the wearer's position.
  auto missile = create_proc_action<generic_proc_t>( "prototype_pocket_forge_missile", effect,
                                                     aoe ? 1324191 : 1324177 );
  auto damage_spell = missile->data().effectN( 1 ).trigger();
  if ( aoe )
  {
    auto blast = create_proc_action<generic_aoe_proc_t>( "arcane_forgeblast", effect, damage_spell, false );
    blast->split_aoe_damage = false;
    blast->reduced_aoe_targets = 8;
    blast->base_dd_min = blast->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
    missile->impact_action = blast;
  }
  else
  {
    p->sim->error( UNVERIFIED_VALUE,
      "Prototype Pocket Forge: uses Focused Beam's spell school and duration, which differ from the tooltip." );
    auto beam = create_proc_action<generic_proc_t>( "focused_beam", effect, damage_spell );
    beam->base_td = effect.driver()->effectN( 1 ).average( effect );
    missile->impact_action = beam;
  }

  missile->impact_action->base_multiplier *= role_mult( p, p->find_spell( aoe ? 1324097 : 1324090 ) );
  missile->add_child( missile->impact_action );
  effect.execute_action = missile;
  new dbc_proc_callback_t( effect.player, effect );
}

// 1319390 use, 1328445 stat value
void cosmic_communicator( special_effect_t& effect )
{
  auto p = effect.player;
  const auto& mode = p->midnight_opts.cosmic_communicator_experiment;
  const auto delay = p->midnight_opts.cosmic_communicator_completion_delay;

  stat_e stat = STAT_MASTERY_RATING;
  if ( util::str_compare_ci( mode, "crit" ) )
    stat = STAT_CRIT_RATING;
  else if ( util::str_compare_ci( mode, "haste" ) )
    stat = STAT_HASTE_RATING;
  else if ( !util::str_compare_ci( mode, "mastery" ) )
    throw std::invalid_argument( "midnight.cosmic_communicator_experiment must be mastery, crit, or haste." );

  auto window = create_buff<buff_t>( p, "cosmic_communicator_experiment", effect.driver() )
                  ->set_max_stack( stat == STAT_MASTERY_RATING ? 5 : 1 )
                  ->set_initial_stack_to_max_stack()
                  ->set_chance( 1.0 );

  auto reward_spell = stat == STAT_MASTERY_RATING ? p->find_spell( 1328474 ) : spell_data_t::nil();
  if ( !reward_spell->ok() )
    reward_spell = effect.driver();

  auto name = stat == STAT_MASTERY_RATING ? "cosmic_communicator_mastery" :
              stat == STAT_CRIT_RATING ? "cosmic_communicator_crit" : "cosmic_communicator_haste";
  auto reward = create_buff<stat_buff_t>( p, name, reward_spell )
                  ->add_stat( stat, p->find_spell( 1328445 )->effectN( 1 ).average( effect ) )
                  ->set_cooldown( 0_ms )  // Only the item use starts the cooldown.
                  ->set_duration( effect.driver()->duration() )
                  ->set_chance( 1.0 );

  effect.custom_buff = window;
  effect.stat = stat;
  effect.buff_list.push_back( reward );
  effect.disable_action();

  if ( stat != STAT_MASTERY_RATING )
  {
    // Movement tasks are not represented directly in SimC. Let the player specify
    // when they complete the jumping or ground-ring experiment after use.
    if ( delay < 0_ms || delay >= effect.driver()->duration() )
      throw std::invalid_argument( "Set midnight.cosmic_communicator_completion_delay to a time within the experiment window for crit or haste." );

    window->set_stack_change_callback( [ p, window, reward, delay ]( buff_t*, int old_stacks, int new_stacks ) {
      if ( old_stacks == 0 && new_stacks > 0 )
        make_event( *p->sim, delay, [ window, reward ] {
          if ( window->check() )
          {
            reward->trigger();
            window->expire();
          }
        } );
    } );
    return;
  }

  auto cast = new special_effect_t( p );
  cast->name_str = "cosmic_communicator_cast";
  cast->spell_id = effect.spell_id;
  cast->proc_flags_ = PF_CAST_SUCCESSFUL;
  cast->proc_flags2_ = PF2_CAST_DAMAGE;
  cast->proc_chance_ = 1.0;
  cast->cooldown_ = 0_ms; // The on-use effect owns the cooldown.
  cast->set_can_only_proc_from_class_abilities( true );
  cast->set_can_proc_from_procs( false );
  p->special_effects.push_back( cast );

  p->callbacks.register_callback_execute_function( cast->spell_id, [ window, reward ]( auto, auto, auto, auto ) {
    if ( window->check() == 1 )
      reward->trigger();
    window->decrement();
  } );

  auto cb = new dbc_proc_callback_t( p, *cast );
  cb->activate_with_buff( window );
}

// These items require a tank specialization even when a profile overrides its role.
bool has_tank_specialization( const player_t* p )
{
  static constexpr specialization_e tanks[] = { DEATH_KNIGHT_BLOOD, DEMON_HUNTER_VENGEANCE, DRUID_GUARDIAN,
                                                MONK_BREWMASTER, PALADIN_PROTECTION, WARRIOR_PROTECTION };
  return range::contains( tanks, p->specialization() );
}

// The encounter reset clears stored charges and marks, but the first periodic tick varies with the pull.
template <typename F>
void register_periodic_item_tick( const special_effect_t& effect, F tick )
{
  auto period = effect.driver()->effectN( 1 ).period();
  effect.player->register_combat_begin( [ period, tick ]( player_t* p ) {
    make_event( *p->sim, p->rng().range( 1_ms, period ), [ p, period, tick ] {
      tick();
      make_repeating_event( *p->sim, period, tick );
    } );
  } );
}

// 1319422 periodic charge and mitigation values, 1324876 Realmguard Shielding
void repurposed_realmguard_canister( special_effect_t& effect )
{
  auto p = effect.player;
  if ( !has_tank_specialization( p ) )
    return;

  auto charges = create_buff<stat_buff_t>( p, "realmguard_shielding", effect.driver() )
                   ->add_stat( p->convert_hybrid_stat( STAT_STR_AGI ), effect.driver()->effectN( 1 ).average( effect ) )
                   ->set_max_stack( 6 )
                   ->set_duration( 0_ms )
                   ->set_period( 0_ms )
                   ->set_refresh_behavior( buff_refresh_behavior::DISABLED )
                   ->set_chance( 1.0 );

  p->sim->error( UNVERIFIED_VALUE,
    "Repurposed Realmguard Canister: assumes a uniform first tick and models mitigation as an instant absorb." );
  effect.buff_list.push_back( charges );
  register_periodic_item_tick( effect, [ charges ] { charges->trigger(); } );

  double cap = effect.driver()->effectN( 2 ).average( effect );
  double reduction = effect.driver()->effectN( 3 ).percent();
  double threshold = effect.driver()->effectN( 4 ).percent();

  p->instant_absorb_list.try_emplace( effect.spell_id, p, effect.driver(), "realmguard_shielding",
    [ p, charges, cap, reduction, threshold ]( const action_state_t* s ) {
      // Keeper's Forgebeacon did not consume Realmguard charges on its self-hit in PTR logs.
      if ( !charges->check() || ( s->action && s->action->id == 1328196 ) ||
           s->result_amount <= p->max_health() * threshold )
        return 0.0;

      charges->decrement();
      return std::min( cap, s->result_amount * reduction );
    } );
}


// 1319398 use, 1327980 damage value, 1328148 lightning, 1328196 self damage
void keepers_forgebeacon( special_effect_t& effect )
{
  auto p = effect.player;
  effect.disable_action();
  if ( !has_tank_specialization( p ) )
  {
    effect.disable_buff();
    return;
  }

  auto lightning = create_proc_action<generic_aoe_proc_t>( "keepers_forgebeacon", effect, 1328148, false );
  lightning->split_aoe_damage = false;
  lightning->base_dd_min = lightning->base_dd_max = p->find_spell( 1327980 )->effectN( 1 ).average( effect );

  auto shield = create_buff<buff_t>( p, "titanforged", effect.driver() )
                  ->set_period( effect.driver()->effectN( 2 ).period() )
                  ->set_freeze_stacks( true )
                  ->set_tick_callback( [ lightning, p ]( buff_t*, int, timespan_t ) {
                    if ( p->target && !p->target->is_sleeping() )
                      lightning->execute_on_target( p->target );
                  } );

  struct forgebeacon_self_t : public generic_proc_t
  {
    forgebeacon_self_t( const special_effect_t& e ) : generic_proc_t( e, "keepers_forgebeacon_self", 1328196 )
    {
      stats->type = STATS_NEUTRAL;
      caster_callbacks = false;
      may_miss = false;
      target = player;
      // Take Max Health% Damage is not parsed as direct damage. Snapshot the wearer's mitigation.
      snapshot_flags |= STATE_TGT_MITG_DA;
    }

    double composite_leech( const action_state_t* ) const override
    {
      return 0.0;
    }
  };

  auto self_damage = create_proc_action<forgebeacon_self_t>( "keepers_forgebeacon_self", effect );

  // 1328196 cannot kill its target. Apply the floor after mitigation and all absorbs.
  p->assessor_out_damage.add( assessor::TARGET_DAMAGE - 1, [ self_damage ]( result_amount_type, action_state_t* s ) {
    if ( s->action == self_damage )
      s->result_amount = std::min( s->result_amount, std::max( 0.0, s->target->current_health() - 1.0 ) );
    return assessor::CONTINUE;
  } );

  shield->set_stack_change_callback( [ p, self_damage ]( buff_t*, int old_stacks, int new_stacks ) {
    if ( !old_stacks && new_stacks )
      self_damage->execute_on_target( p, p->max_health() * self_damage->data().effectN( 1 ).percent() );
  } );

  double self_absorb = effect.driver()->effectN( 3 ).percent();
  double threshold = effect.driver()->effectN( 4 ).percent();
  p->instant_absorb_list.try_emplace( effect.spell_id, p, effect.driver(), "titanforged",
    [ p, shield, threshold, self_damage, self_absorb ]( const action_state_t* state ) {
      if ( !shield->check() )
        return 0.0;

      // On activation Titanforged absorbs 1% of maximum health, even on a mitigated hit.
      if ( state->action == self_damage )
        return p->max_health() * self_absorb;

      if ( state->result_amount > p->max_health() * threshold )
      {
        shield->expire();
        return 0.0;
      }

      return state->result_amount;
    } );
  effect.custom_buff = shield;
}

// 1312036 equip driver, 1318427 stacking buff
void foremans_shiny_bucket_equip( special_effect_t& effect )
{
  effect.custom_buff = create_buff<buff_t>( effect.player, effect.trigger() )
                         ->set_refresh_behavior( buff_refresh_behavior::DISABLED );
  new dbc_proc_callback_t( effect.player, effect );
}

// 1319137 use, 1329774 guardian aura, 1312069 summon, 1318434 attack
void foremans_shiny_bucket( special_effect_t& effect )
{
  struct shining_cragcleave_t : public generic_aoe_proc_t
  {
    shining_cragcleave_t( const special_effect_t& e )
      : generic_aoe_proc_t( e, "shining_cragcleave", 1318434, false )
    {
      // The guardian's attacks should not trigger the wearer's procs or Leech.
      caster_callbacks = false;
      split_aoe_damage = false;
    }

    double composite_leech( const action_state_t* ) const override
    {
      return 0.0;
    }
  };

  struct shiny_bucket_t : public generic_proc_t
  {
    buff_t* shinies;
    buff_t* guardian;
    action_t* cragcleave;
    double health_per_shiny;
    double damage_per_shiny;
    timespan_t summon_delay;

    shiny_bucket_t( const special_effect_t& e )
      : generic_proc_t( e, "foremans_shiny_bucket", e.driver() ),
        shinies( create_buff<buff_t>( e.player, e.player->find_spell( 1318427 ) ) ),
        guardian( create_buff<buff_t>( e.player, "foremans_gronnling", e.player->find_spell( 1329774 ) ) ),
        cragcleave( create_proc_action<shining_cragcleave_t>( "shining_cragcleave", e ) ),
        health_per_shiny( e.player->find_spell( 1312036 )->effectN( 1 ).average( e ) ),
        damage_per_shiny( e.player->find_spell( 1312036 )->effectN( 2 ).average( e ) ),
        summon_delay( timespan_t::from_seconds( e.driver()->missile_speed() ) )
    {
      harmful = false;
      // Model the guardian's documented Cragcleave cast continuously for its lifetime.
      // Its independent health and other attacks are not present in the client data.
      guardian->set_period( cragcleave->data().cast_time() )
        ->set_freeze_stacks( true )  // Preserve the guardian's remaining health between attacks.
        ->set_tick_callback( [ this ]( buff_t*, int, timespan_t ) {
          if ( player->target && !player->target->is_sleeping() )
            cragcleave->execute_on_target( player->target );
        } );
      add_child( cragcleave );
    }

    bool ready() override
    {
      return shinies->check() > 0 && generic_proc_t::ready();
    }

    void execute() override
    {
      generic_proc_t::execute();
      int stacks = shinies->check();
      shinies->expire();
      if ( stacks == 0 )
        return;

      make_event( *sim, summon_delay, [ this, stacks ] {
        cragcleave->base_dd_min = cragcleave->base_dd_max = damage_per_shiny * stacks;
        guardian->trigger( 1, health_per_shiny * stacks );
      } );
    }
  };

  auto p = effect.player;
  p->sim->error( UNVERIFIED_VALUE,
    "Foreman's Shiny Bucket: guardian health and Cragcleave cadence are approximations using the visible spell data." );
  auto use = debug_cast<shiny_bucket_t*>( create_proc_action<shiny_bucket_t>( "foremans_shiny_bucket", effect ) );
  double fraction = p->find_spell( 1312036 )->effectN( 3 ).percent();
  // Only the additional health gained per shiny is exposed in the client data.
  // Use that amount as the guardian's redirect budget.
  p->instant_absorb_list.try_emplace( effect.spell_id, p, p->find_spell( 1329774 ), "foremans_gronnling",
    [ use, fraction ]( const action_state_t* state ) {
      auto guardian = use->guardian;
      if ( !guardian->check() )
        return 0.0;

      double amount = std::min( guardian->check_value(), state->result_amount * fraction );
      guardian->current_value -= amount;
      if ( guardian->check_value() <= 0.0 )
        guardian->expire();

      return amount;
    } );
  effect.has_use_damage_override = true;
  effect.execute_action = use;
}


// Soul-Splinters: 1324896, 1324898, 1324899, 1324900.
stat_buff_t* soul_splinter_reward( player_t* recipient, const special_effect_t& effect )
{
  auto source = effect.player;
  unsigned id;
  stat_e stat;
  const char* name;
  switch ( effect.spell_id )
  {
    case 1324898: id = 1325133; stat = STAT_HASTE_RATING; name = "mending_soul_splinter_haste"; break;
    case 1324899: id = 1325135; stat = STAT_VERSATILITY_RATING; name = "warding_soul_splinter_versatility"; break;
    case 1324900: id = 1325136; stat = STAT_CRIT_RATING; name = "burning_soul_splinter_crit"; break;
    default: return nullptr;
  }

  if ( auto buff = buff_t::find( recipient, name, source ) )
    return debug_cast<stat_buff_t*>( buff );

  auto spell = source->find_spell( id );
  auto reward = make_buff<stat_buff_t>( actor_pair_t( recipient, source ), name, spell );
  if ( recipient == source )
    effect.buff_list.push_back( reward );
  reward->add_stat( stat, 0.0 );
  reward->set_chance( 1.0 );
  if ( !spell->ok() )
    reward->set_duration( 10_s );  // PTR 71569, until 1325133 and 1325136 are extracted.
  return reward;
}

void grant_soul_splinter_reward( stat_buff_t* reward, double value )
{
  if ( value <= 0.0 )
    return;

  reward->stats.front().amount = value;
  reward->trigger();
}

void burning_soul_splinter( special_effect_t& effect )
{
  struct burning_soul_splinter_t : public generic_proc_t
  {
    stat_buff_t* reward;
    double max_reward;

    burning_soul_splinter_t( const special_effect_t& e )
      : generic_proc_t( e, "burning_soul_splinter", 1325774 ),
        reward( soul_splinter_reward( e.player, e ) ),
        max_reward( e.driver()->effectN( 2 ).average( e ) )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
    }

    void impact( action_state_t* s ) override
    {
      const auto health_before = s->target->resources.current[ RESOURCE_HEALTH ];
      generic_proc_t::impact( s );
      if ( health_before > 0 && s->result_amount > health_before &&
           s->target->resources.current[ RESOURCE_HEALTH ] <= 0 )
      {
        const auto excess_fraction = ( s->result_amount - health_before ) / s->result_amount;
        grant_soul_splinter_reward( reward, max_reward * excess_fraction );
      }
    }
  };

  struct burning_cb_t : public dbc_proc_callback_t
  {
    using dbc_proc_callback_t::dbc_proc_callback_t;

    player_t* get_target( player_t* target, action_state_t*, action_t* ) const override
    {
      // The tooltip specifies the current target, even on a different target's periodic tick.
      auto current = listener->target;
      return current && current->is_enemy() && !current->is_sleeping() ? current : target;
    }
  };

  effect.player->sim->error( UNVERIFIED_VALUE,
    "Burning Soul-Splinter: the excess damage is assumed to scale linearly as a fraction of the full hit." );
  effect.execute_action = create_proc_action<burning_soul_splinter_t>( "burning_soul_splinter", effect );
  new burning_cb_t( effect.player, effect );
}

void mending_soul_splinter( special_effect_t& effect )
{
  struct mending_soul_splinter_t : public generic_heal_t
  {
    stat_buff_t* reward;
    double max_reward;

    mending_soul_splinter_t( const special_effect_t& e )
      : generic_heal_t( e, "mending_soul_splinter", 1325048 ),
        reward( soul_splinter_reward( e.player, e ) ),
        max_reward( e.driver()->effectN( 2 ).average( e ) )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
      harmful = false;
      target = player;
    }

    void impact( action_state_t* s ) override
    {
      generic_heal_t::impact( s );
      if ( s->result_total > 0 )
      {
        const auto overheal_fraction = ( s->result_total - s->result_amount ) / s->result_total;
        grant_soul_splinter_reward( reward, max_reward * overheal_fraction );
      }
    }
  };

  effect.player->sim->error( UNVERIFIED_VALUE,
    "Mending Soul-Splinter: the Haste reward is assumed to scale linearly with the overheal fraction." );
  effect.execute_action = create_proc_action<mending_soul_splinter_t>( "mending_soul_splinter", effect );
  // NPC attacks lack the class-ability flag. Restrict the exception to hostile attackers.
  effect.set_can_only_proc_from_class_abilities( false );
  effect.player->callbacks.register_callback_trigger_function(
    effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
    []( auto, const auto&, player_t*, action_state_t* s, auto ) {
      return s && s->action->player->is_enemy();
    } );
  new dbc_proc_callback_t( effect.player, effect );
}

// Include eligible fights without a proc on each worker. Actor activation clears list callbacks,
// so register once at the first pre-pull and defer new pets until their construction is complete.
void init_pet_shields( player_t* source, std::function<void( player_t* )> init )
{
  source->register_precombat_begin( [ init ]( player_t* p ) {
    if ( p->sim->current_iteration != 0 )
      return;

    for ( auto pet : p->sim->healing_pet_list )
      init( pet );

    p->sim->healing_pet_list.register_callback( [ init ]( player_t* pet ) {
      pet->register_init_finished_callback( init );
    } );
  } );
}

void warding_soul_splinter( special_effect_t& effect )
{
  struct warding_shield_t : public absorb_buff_t
  {
    stat_buff_t* reward;
    double shield_amount;
    double max_reward;

    warding_shield_t( player_t* t, const special_effect_t& e )
      : absorb_buff_t( actor_pair_t( t, e.player ), "warding_soul_splinter_shield", e.player->find_spell( 1325218 ) ),
        reward( soul_splinter_reward( t, e ) ),
        shield_amount( e.driver()->effectN( 1 ).average( e ) ),
        max_reward( e.driver()->effectN( 2 ).average( e ) )
    {
      set_default_value( shield_amount );
      set_chance( 1.0 );
      set_absorb_source( e.player->get_stats( "warding_soul_splinter" ) );
    }

    void expire_override( int stacks, timespan_t remaining ) override
    {
      const auto fraction = std::clamp( current_value / shield_amount, 0.0, 1.0 );
      absorb_buff_t::expire_override( stacks, remaining );
      if ( remaining == 0_ms && !player->is_sleeping() && !sim->event_mgr.canceled )
        grant_soul_splinter_reward( reward, max_reward * fraction );
    }
  };

  effect.player->sim->error( UNVERIFIED_VALUE,
    "Warding Soul-Splinter: the Versatility reward is assumed to scale linearly with remaining absorb." );
  // Collect zero samples before the first proc, including on workers with no procs.
  for ( auto ally : effect.player->sim->healing_no_pet_list )
    make_buff<warding_shield_t>( ally, effect );
  init_pet_shields( effect.player, [ &effect ]( player_t* pet ) { make_buff<warding_shield_t>( pet, effect ); } );

  // Pet buff means use the pet's active iterations. Count grants on the wearer across all fights.
  auto grants = effect.player->get_proc( "Warding Soul-Splinter Shields" );
  effect.player->callbacks.register_callback_trigger_function(
    effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
    []( auto, const auto&, player_t* target, auto, auto ) {
      return target && !target->is_enemy() && !target->is_sleeping();
    } );
  effect.player->callbacks.register_callback_execute_function( effect.spell_id,
    [ &effect, grants ]( auto, auto, player_t* target, auto ) {
      if ( !target || target->is_enemy() || target->is_sleeping() )
        return;
      auto shield = buff_t::find( target, "warding_soul_splinter_shield", effect.player );
      if ( shield && shield->trigger() )
        grants->occur();
    } );
  new dbc_proc_callback_t( effect.player, effect );
}

void world_souls_fleeting_splinter( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( 1325134 ) )
    ->add_stat( STAT_MASTERY_RATING, effect.driver()->effectN( 1 ).average( effect ) );

  auto cooldown = effect.player->get_cooldown( "dormant_world_souls_fleeting_splinter" );
  cooldown->duration = effect.player->find_spell( 1325815 )->duration();

  effect.player->sim->error( UNVERIFIED_VALUE,
    "World Soul's Fleeting Splinter: the once-per-five-minute companion reward is assumed to grant its full stat value." );
  effect.player->callbacks.register_callback_execute_function( effect.spell_id,
    [ &effect, cooldown ]( auto, auto, auto, auto ) {
      effect.custom_buff->trigger();
      if ( !cooldown->up() )
        return;

      for ( unsigned id : { 1324898u, 1324899u, 1324900u } )
      {
        if ( auto companion = find_special_effect( effect.player, id ) )
        {
          auto reward = soul_splinter_reward( effect.player, *companion );
          grant_soul_splinter_reward( reward, companion->driver()->effectN( 2 ).average( *companion ) );
          cooldown->start();
          break;
        }
      }
    } );

  new dbc_proc_callback_t( effect.player, effect );
}


// 1319408 driver, 1325869 Innermost Fears Revealed, 1325985 Shattered Fears.
void fragment_of_ephemeral_futures( special_effect_t& effect )
{
  struct fragment_cb_t : public dbc_proc_callback_t
  {
    target_specific_t<buff_t> marks{ false };
    target_specific_t<std::unordered_map<stat_e, buff_t*>> buffs;

    fragment_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {
      // Both marked allies and their highest ratings can vary between iterations.
      for ( auto p : listener->sim->healing_no_pet_list )
      {
        // 1325869 is missing from the generated PTR data. Marks persist across subsequent ticks.
        if ( p != listener )
          marks[ p ] = make_buff( actor_pair_t{ p, listener }, "innermost_fears_revealed" );

        auto amount = e.driver()->effectN( p == listener ? 1 : 2 ).average( e );
        buffs[ p ] = new std::unordered_map<stat_e, buff_t*>();
        for ( auto stat : secondary_ratings )
        {
          auto name = fmt::format( "shattered_fears_{}", util::stat_type_abbrev( stat ) );
          auto buff = make_buff<stat_buff_t>( actor_pair_t{ p, listener }, name, listener->find_spell( 1325985 ) )
                        ->add_stat( stat, amount )
                        ->set_chance( 1.0 );
          ( *buffs[ p ] )[ stat ] = buff;
          if ( p == listener )
            e.buff_list.push_back( buff );
        }
      }
    }

    void mark_ally()
    {
      if ( listener->is_sleeping() )
        return;

      std::vector<player_t*> allies;
      for ( auto p : listener->sim->healing_no_pet_list )
        if ( p != listener && !p->is_sleeping() && !marks[ p ]->check() )
          allies.push_back( p );

      if ( !allies.empty() )
        marks[ rng().range( allies ) ]->trigger();
    }

    void grant_reward( player_t* recipient )
    {
      // Shattered Fears is a single aura per source, even if the highest rating changes.
      auto& rewards = *buffs[ recipient ];
      auto highest = util::highest_stat( recipient, secondary_ratings );
      for ( auto [ stat, buff ] : rewards )
        if ( stat != highest )
          buff->expire();
      rewards.at( highest )->trigger();
    }

    void execute( const spell_data_t*, player_t*, action_state_t* s ) override
    {
      if ( !s || s->result_type != result_amount_type::HEAL_DIRECT || !s->target || s->target->is_sleeping() )
        return;

      auto ally = s->target;
      auto mark = marks[ ally ];
      if ( !mark || !mark->check() )
        return;

      // A multi-target heal can clear several marks, including on fully overhealed targets.
      mark->expire();
      grant_reward( listener );
      grant_reward( ally );
    }
  };

  effect.player->sim->error( UNVERIFIED_VALUE,
    "Fragment of Ephemeral Futures: assumes a uniform first tick and random selection among unmarked non-pet allies." );
  auto cb = new fragment_cb_t( effect );
  register_periodic_item_tick( effect, [ cb ] { cb->mark_ally(); } );
}


// 1319932 storage driver, 1325769 use, 1325466 shield (PTR combat logs).
void purified_heart_of_madness( special_effect_t& effect )
{
  // The actual shield is 1325466. The 71569 client has a 20-second absorb aura,
  // but the generated spell data does not yet include it.
  auto shield = effect.player->find_spell( 1325466 );
  if ( !shield->ok() )
    shield = effect.driver();

  auto equip = find_special_effect( effect.player, 1319932 );
  if ( !equip )
    return;

  struct purified_heart_t : public proc_heal_t
  {
    target_specific_t<absorb_buff_t> shields{ false };
    proc_t* grants;
    double stored = 0.0;
    double cap;
    double fraction;

    purified_heart_t( const special_effect_t& e, const special_effect_t& equip, const spell_data_t* shield_data )
      : proc_heal_t( "purified_heart_of_madness", e.player, shield_data, e.item ),
        grants( e.player->get_proc( "Purified Heart of Madness Shields" ) ),
        cap( equip.driver()->effectN( 1 ).average( e ) ),
        fraction( equip.driver()->effectN( 2 ).percent() )
    {
      harmful = false;
      callbacks = false;
      may_crit = false;
      target = player;
      for ( auto ally : sim->healing_no_pet_list )
        if ( ally != player )
          get_shield( ally );
      init_pet_shields( player, [ this ]( player_t* pet ) { get_shield( pet ); } );
    }

    absorb_buff_t* get_shield( player_t* ally )
    {
      // Pets can be created after item initialization.
      if ( !shields[ ally ] )
      {
        auto buff = make_buff<absorb_buff_t>( actor_pair_t{ ally, player }, "purified_heart_of_madness", &data() );
        buff->set_absorb_source( stats );
        if ( data().id() != 1325466 )
          buff->set_duration( 20_s ); // SpellDuration ID 18 in the 71569 client.
        buff->set_cooldown( 0_ms ); // The use action owns the cooldown, not the recipient's shield.
        shields[ ally ] = buff;
      }
      return shields[ ally ];
    }

    void reset() override
    {
      proc_heal_t::reset();
      stored = 0.0;
    }

    void store( action_state_t* s )
    {
      if ( s && ( s->result_type == result_amount_type::HEAL_DIRECT ||
                  s->result_type == result_amount_type::HEAL_OVER_TIME ) )
        stored = std::min( cap, stored + fraction * s->result_amount );
    }

    bool ready() override
    {
      return stored > 0.0 && proc_heal_t::ready() && sim->player_non_sleeping_list.size() > 1;
    }

    // Only the motes contribute absorption. The release itself does not heal the wearer.
    void impact( action_state_t* ) override {}

    void execute() override
    {
      std::vector<player_t*> allies;
      for ( auto p : sim->player_non_sleeping_list )
        if ( p != player )
          allies.push_back( p );

      // PTR logs include pets and full-health allies. Prefer injured allies and break ties randomly.
      if ( allies.size() > 4 )
      {
        rng().shuffle( allies.begin(), allies.end() );
        range::sort( allies, []( player_t* a, player_t* b ) {
          return a->health_percentage() < b->health_percentage();
        } );
        allies.resize( 4 );
      }

      if ( allies.empty() )
        return;

      double amount = stored / allies.size();
      sim->print_debug( "{} releases {} total Purified Heart of Madness healing to {} allies", *player,
                        stored, allies.size() );
      stored = 0.0;
      target = player;
      proc_heal_t::execute();

      // PTR +18, 64 motes: mean delay 676 ms, observed range 302-1423 ms.
      for ( auto ally : allies )
      {
        auto delay = rng().gauss_ab( 675_ms, 220_ms, 300_ms, 1450_ms );
        make_event( *sim, delay, [ this, ally, spawn = ally->actor_spawn_index, amount ] {
          if ( !ally->is_sleeping() && ally->actor_spawn_index == spawn && get_shield( ally )->trigger( -1, amount ) )
            grants->occur();
        } );
      }
    }
  };

  effect.player->sim->error( UNVERIFIED_VALUE,
    "Purified Heart of Madness: assumes lowest health first, excludes the wearer and estimates mote travel times." );
  auto release = debug_cast<purified_heart_t*>(
    create_proc_action<purified_heart_t>( "purified_heart_of_madness", effect, *equip, shield ) );
  effect.execute_action = release;

  effect.player->callbacks.register_callback_execute_function( equip->spell_id,
    [ release ]( auto, auto, auto, action_state_t* s ) { release->store( s ); } );
  new dbc_proc_callback_t( effect.player, *equip );
}

// Overloaded Titancore
// 1319654 Driver
// 1327463 ???
// 1327217 Damage
// 1327171 Buff & crit driver
void overloaded_titancore( special_effect_t& effect )
{
  struct overheat_buff_t : public stat_buff_t
  {
    action_t* titanic_strike;
    int titanic_strike_stacks;
    int titanic_strikes_cast;

    overheat_buff_t( const special_effect_t& e )
      : stat_buff_t( e.player, "overheat", e.player->find_spell( 1327171 ) ),
        titanic_strike( nullptr ),
        titanic_strike_stacks( 0 ),
        titanic_strikes_cast( 0 )
    {
      set_stat_from_effect_type( A_MOD_RATING, e.driver()->effectN( 1 ).average( e ) );
      set_refresh_behavior( buff_refresh_behavior::DISABLED );
      set_cooldown( 0_ms );  // Handled by the special effect 

      titanic_strike = create_proc_action<generic_proc_t>( "titanic_strike", e, e.player->find_spell( 1327217 ) );
      titanic_strike->base_dd_min = titanic_strike->base_dd_max = e.driver()->effectN( 2 ).average( e );

      titanic_strike_stacks = as<int>( e.driver()->effectN( 3 ).base_value() );
    }

    void bump( int s, double v ) override
    {
      // First proc isnt til the 11th stack. then it seems to increase.
      if( check() <= titanic_strike_stacks )
        stat_buff_t::bump( s, v );

      else
      {
        // Resets back to 1 stack after the proc.
        stat_buff_t::bump( check() - 1, v );

        titanic_strikes_cast++;
        titanic_strike_stacks++; // Oddly increases the stacks required by 1 every time.
        titanic_strike->execute_on_target( player->target );
      }
    }

    void expire_override( int s, timespan_t r ) override
    {
      stat_buff_t::expire_override( s, r );
      if ( titanic_strikes_cast > 0 )
      {
        titanic_strike_stacks -= titanic_strikes_cast;
        titanic_strikes_cast = 0;
      }
    }
  };

  auto buff = make_buff<overheat_buff_t>( effect );

  auto crit_effect = new special_effect_t( effect.player );
  crit_effect->name_str = "overheat_crit";
  crit_effect->spell_id = 1327171;
  crit_effect->custom_buff  = buff;
  crit_effect->proc_flags_  = PF2_ALL_HIT;
  crit_effect->proc_flags2_ = PF2_CRIT;

  effect.player->special_effects.push_back( crit_effect );
  auto overheat_cb = new dbc_proc_callback_t( effect.player, *crit_effect );
  overheat_cb->activate_with_buff( buff );

  effect.custom_buff = buff;
  new dbc_proc_callback_t( effect.player, effect );
}

}  // namespace trinkets

namespace weapons
{
// 1253357 abyss driver
// 1265822 abyss damage
// 1253359 radiant driver
// 1266012 radiant damage
// 1265823 void tear
// 1253358 set
void torments_duality( special_effect_t& effect )
{
  struct torments_duality_cb_t : public dbc_proc_callback_t
  {
    torments_duality_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {
      // hardcoded since abyss sabre won't always be equipped
      target_debuff = e.player->find_spell( 1265823 );
    }

    buff_t* create_debuff( player_t* t ) override
    {
      if ( auto debuff = buff_t::find( t, "void_tear", listener ) )
        return debuff;

      return make_buff( actor_pair_t( t, listener ), "void_tear", target_debuff );
    }
  };

  auto proxy = effect.player->find_action( "torments_duality" );
  if ( !proxy )
  {
    proxy = new action_t( action_e::ACTION_OTHER, "torments_duality", effect.player );
    proxy->name_str_reporting = "Torment's Duality";
  }

  if ( effect.spell_id == 1253357 )  // abyss sabre
  {
    auto damage = create_proc_action<generic_proc_t>( "abyss_sabre", effect, effect.trigger() );
    damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
    proxy->add_child( damage );

    // two stacks at a time with set
    auto stacks = find_special_effect( effect.player, 1253358 ) ? 2 : 1;

    effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ damage, stacks ]( dbc_proc_callback_t* cb, auto, player_t* t, auto ) {
        damage->execute_on_target( t );
        cb->get_debuff( t )->trigger( stacks );
      } );
  }
  else if ( effect.spell_id == 1253359 )  // radiant foil
  {
    effect.player->sim->error( UNVERIFIED_VALUE,
      "Torment's Duality: Damage increase to Radiant Foil per purified Void Tear is assumed to be added to the base "
      "damage before multipliers." );

    auto damage = create_proc_action<generic_proc_t>( "radiant_foil", effect, effect.trigger() );
    damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
    proxy->add_child( damage );

    // assume additional damage per stack is added to base damage
    auto void_add = effect.driver()->effectN( 2 ).average( effect );

    effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ damage, void_add ]( dbc_proc_callback_t* cb, auto, player_t* t, auto ) {
        auto _debuff = cb->get_debuff( t );

        damage->base_dd_adder = void_add * _debuff->check();
        damage->execute_on_target( t );
        damage->base_dd_adder = 0.0;

        _debuff->expire();
      } );
  }

  new torments_duality_cb_t( effect );
}

// Lightless Lament
// 1266257 driver (RPPM equip proc)
// 1266591 missile (intermediate, triggered by driver)
// 1266592 AoE damage (Cosmic, 8yd radius, triggered by missile)
void lightless_lament( special_effect_t& effect )
{
  auto missile = create_proc_action<generic_proc_t>( "heavens_glaive_missile", effect, effect.trigger() );
  auto damage = create_proc_action<generic_aoe_proc_t>( "heavens_glaive", effect,
      missile->data().effectN( 1 ).trigger() );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  missile->add_child( damage );
  missile->impact_action = damage;

  effect.execute_action = missile;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1250529 driver
// 1250528 damage
void murder_row_fishhook( special_effect_t& effect )
{
  auto dot = create_proc_action<generic_proc_t>( "murder_row_fishhook", effect, effect.trigger() );
  dot->base_dd_min = dot->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  dot->base_multiplier *= role_mult( effect );

  effect.execute_action = dot;

  new dbc_proc_callback_t( effect.player, effect );
}

// Polished Lightwood Channeler
// 1296874 driver
// 1296979 missile
// 1296876 Searing Lightblast (aoe)
void polished_lightwood_channeler( special_effect_t& effect )
{
  auto missile = create_proc_action<generic_proc_t>( "searing_lightblast_missile", effect, 1296979 );
  auto damage  = create_proc_action<generic_aoe_proc_t>( "searing_lightblast", effect,
      missile->data().effectN( 1 ).trigger() );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  missile->dual = true;
  missile->impact_action = damage;
  missile->stats = damage->stats;
  damage->stats->action_list.push_back( missile );

  effect.execute_action = missile;

  new dbc_proc_callback_t( effect.player, effect );
}

// Jan'thrazet, the Soul Fang
// 1298085 driver
// 1305360 Soul Fang Alacrity (haste buff)
void janthrazet_the_soul_fang( special_effect_t& effect )
{
  auto buff = create_buff<stat_buff_t>( effect.player, "soul_fang_alacrity", effect.player->find_spell( 1305360 ) )
    ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 2 ).average( effect ) );

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// Sharpened Lightwood Slasher
// 1296732 driver
// 1296735 damage
void sharpened_lightwood_slasher( special_effect_t& effect )
{
  auto damage =
    create_proc_action<generic_proc_t>( "searing_lightwood", effect, 1296735 );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );

  effect.execute_action = damage;

  new dbc_proc_callback_t( effect.player, effect );
}

// Zatha'tek, Breath of Corruption
// 1298023 Driver
// 1305391 Buff
// 1305395 Damage
void zathatek_breath_of_corruption( special_effect_t& effect )
{
  struct breath_of_corruption_t : generic_proc_t
  {
    double necrotic_tear_mul;

    breath_of_corruption_t( const special_effect_t& effect )
      : generic_proc_t( effect, "breath_of_corruption", effect.player->find_spell( 1305395 ) ),
        necrotic_tear_mul( effect.driver()->effectN( 2 ).percent() )
    {
      base_dd_min = base_dd_max = effect.driver()->effectN( 1 ).average( effect );
      base_multiplier *= role_mult( effect );
      target_debuff = effect.player->find_spell( 1305391 );
    }

    buff_t* create_debuff( player_t* t ) override
    {
      return generic_proc_t::create_debuff( t )
        ->set_constant_behavior( buff_constant_behavior::NEVER_CONSTANT )
        ->set_default_value( necrotic_tear_mul );
    }

    void impact( action_state_t* s ) override
    {
      generic_proc_t::impact( s );

      get_debuff( s->target )->trigger();
    }

    double composite_da_multiplier( const action_state_t* state ) const override
    {
      double m = generic_proc_t::composite_da_multiplier( state );

      if ( auto _debuff = find_debuff( state->target ) )
        m *= 1.0 + _debuff->check_stack_value();

      return m;
    }
  };

  auto proc             = create_proc_action<breath_of_corruption_t>( "breath_of_corruption", effect );
  effect.execute_action = proc;

  new dbc_proc_callback_t( effect.player, effect );
}

// Light's Justice
// 1309762 Driver
// 1309766 Buff (Driver effect 1 val)
// 1309782 Damage (Driver effect 2 val)
void lights_justice( special_effect_t& effect )
{
  auto buff_spell = effect.trigger();
  auto buff       = create_buff<stat_buff_t>( effect.player, "lights_justice", buff_spell )
                        ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) )
                        ->set_rppm( RPPM_DISABLE );  // Disable RPPM checks on the buff, this is for the damage trigger.

  auto damage         = create_proc_action<generic_proc_t>( "lights_justice_damage", effect, 1309782 );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  auto damage_proc            = new special_effect_t( effect.player );
  damage_proc->name_str       = "lights_justice_damage_proc";
  damage_proc->spell_id       = buff_spell->id();
  damage_proc->proc_flags2_   = PF2_ALL_HIT;
  damage_proc->execute_action = damage;
  effect.player->special_effects.push_back( damage_proc );

  auto damage_cb = new dbc_proc_callback_t( effect.player, *damage_proc );
  damage_cb->activate_with_buff( buff );

  effect.custom_buff = buff;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1312105 driver, 1319620 chained damage
void extirpators_ruinous_greatspear( special_effect_t& effect )
{
  auto strike = create_proc_action<generic_proc_t>( effect.name(), effect, effect.trigger() );
  strike->base_dd_min = strike->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  strike->base_multiplier *= role_mult( effect );

  effect.execute_action = strike;
  new dbc_proc_callback_t( effect.player, effect );
}

// 1323376 driver, 1323455 stat buff
void celestial_earthshaper( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.trigger() )
    ->add_stat( effect.player->convert_hybrid_stat( STAT_STR_AGI ),
                effect.driver()->effectN( 1 ).average( effect ) );
  new dbc_proc_callback_t( effect.player, effect );
}

}  // namespace weapons

namespace armors
{
// Eternal Voidsong Chain
// 1271211 Driver
// 1271226 DoT
void eternal_voidsong_chain( special_effect_t& effect )
{
  auto dot     = create_proc_action<generic_proc_t>( "voidstalker_sting", effect, 1271226 );
  dot->base_td = effect.driver()->effectN( 1 ).average( effect );
  dot->base_td_multiplier *= role_mult( effect );

  effect.execute_action = dot;

  effect.player->callbacks.register_callback_trigger_function(
      effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
      []( auto, const auto&, auto, action_state_t* s, auto ) {
        return dbc::has_common_school( s->action->get_school(), SCHOOL_SHADOW );
      } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1243883 driver
// 1258590 spread counter debuff
// 1258604 dot
// 1258845 direct damage (unknown?)
void necrotic_hexweave( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Necrotic Hexweave: Implementation assumes hex can only be spread to non-hexed targets, "
    "and each spread applies a full duration hex that cannot spread further." );

  struct necrotic_hexweave_cb_t : public dbc_proc_callback_t
  {
    action_t* dot;

    necrotic_hexweave_cb_t( const special_effect_t& e ) : dbc_proc_callback_t( e.player, e )
    {
      dot = create_proc_action<generic_proc_t>( "necrotic_hex", e, 1258604 );
      dot->base_td = e.driver()->effectN( 1 ).average( e );
      dot->base_multiplier *= role_mult( e );

      target_debuff = e.trigger();
    }

    buff_t* create_debuff( player_t* t ) override
    {
      return dbc_proc_callback_t::create_debuff( t )
        ->set_initial_stack_to_max_stack()
        ->set_tick_callback( [ this ]( buff_t* b, auto, auto ) {
          if ( b->check() )  // last stack must remain
          {
            auto tl = dot->target_list();  // make a copy
            rng().shuffle( tl.begin(), tl.end() );
            for ( auto t : tl )
            {
              auto target_dot = dot->find_dot( t );
              if ( !target_dot || !target_dot->is_ticking() )
              {
                b->decrement();
                dot->execute_on_target( t );
                break;
              }
            }
          }
        } );
    }

    void execute( const spell_data_t*, player_t* t, action_state_t* ) override
    {
      dot->execute_on_target( t );
      get_debuff( t )->trigger();
    }
  };

  new necrotic_hexweave_cb_t( effect );
}

// 1243876 driver
// 1258545 delay
// 1258556 damage
void rangergenerals_call( special_effect_t& effect )
{
  auto damage =
    create_proc_action<generic_proc_t>( "surprise_attack", effect, effect.trigger()->effectN( 1 ).trigger() );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  auto delay = timespan_t::from_millis( effect.trigger()->effectN( 1 ).misc_value1() );

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ damage, delay ]( const dbc_proc_callback_t* cb, auto, player_t* t, auto ) {
      make_event( *cb->listener->sim, delay, [ damage, t = t ] {
        damage->execute_on_target( t );
      } );
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1243903 driver
// 1246714 orb duration
// 1246739 buffs
void azerothian_power( special_effect_t& effect )
{
  // create all the stat buffs
  std::unordered_map<stat_e, buff_t*> buffs;

  create_all_stat_buffs( effect, effect.player->find_spell( 1246739 ), 0.0, [ &buffs ]( stat_e s, buff_t* b ) {
    buffs[ s ] = b;
  } );

  // create the fake tracker buff to track orb spawns
  auto orb = create_buff<buff_t>( effect.player, "azerothian_power_orb", effect.trigger() )
    ->set_quiet( true )
    ->set_stack_behavior( buff_stack_behavior::ASYNCHRONOUS )
    ->set_max_stack( 10 );  // sufficiently high

  effect.custom_buff = orb;

  new dbc_proc_callback_t( effect.player, effect );

  // create a fake callback to proc on next ability that can be cast while moving
  auto pickup = new special_effect_t( effect.player );
  pickup->name_str = "azerothian_power_pickup";
  pickup->spell_id = orb->data().id();
  pickup->proc_flags_ = PF_CAST_SUCCESSFUL;
  pickup->proc_chance_ = 1.0;
  pickup->set_can_only_proc_from_class_abilities( true );
  pickup->set_can_proc_from_procs( false );
  effect.player->special_effects.push_back( pickup );

  struct azerothian_power_pickup_cb_t : public dbc_proc_callback_t
  {
    std::unordered_map<stat_e, buff_t*> buffs;
    buff_t* orb;

    azerothian_power_pickup_cb_t( const special_effect_t& e, std::unordered_map<stat_e, buff_t*> map, buff_t* b )
      : dbc_proc_callback_t( e.player, e ), buffs( std::move( map ) ), orb( b )
    {}

    void trigger( const proc_data_t& data, player_t* t, action_state_t* s, proc_trigger_type_e type ) override
    {
      // trigger only if the action is usable while moving
      // we can't just use usable_moving() since it returns false for melee abilities
      if ( ( s->action->trigger_gcd > 0_ms && s->action->execute_time() == 0_ms ) ||
           ( s->action->channeled && s->action->usable_moving() ) )
      {
        dbc_proc_callback_t::trigger( data, t, s, type );
      }
    }

    void execute( const spell_data_t*, player_t*, action_state_t* s ) override
    {
      if ( auto move_delay = s->action->gcd() - 10_ms; orb->remains_gt( move_delay ) )
      {
        make_event( *listener->sim, move_delay, [ this ] {
          buffs.at( util::highest_stat( orb->player, secondary_ratings ) )->trigger();
          orb->decrement();
        } );
      }
    }
  };

  auto cb = new azerothian_power_pickup_cb_t( *pickup, buffs, orb );
  cb->activate_with_buff( orb );
};

// 1241529 driver
// 1241530 buff
void arcanoweave_cord( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.trigger() )
    ->set_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );

  new dbc_proc_callback_t( effect.player, effect );
};

// 1241503 driver
// 1241522 rppm
// 1241502 damage
void sunfire_sash( special_effect_t& effect )
{
  auto damage =
    create_proc_action<generic_proc_t>( "radiant_conflagration", effect, effect.trigger()->effectN( 1 ).trigger() );
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );

  effect.execute_action = damage;
  effect.spell_id = effect.trigger()->id();

  new dbc_proc_callback_t( effect.player, effect );
}

// 1285138 driver
// 1286533 missile
// 1286135 dot
// 1286316 remaining damage
void sporecallers_blooming_loop( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Sporecaller's Blooming Loop: Implementation assumes damage for remaining dot triggers when the missile hits." );
  effect.player->sim->error( UNVERIFIED_VALUE,
    "Sporecaller's Blooming Loop: Calculation for damage from remaining dot has not been verified." );

  struct rotbloom_missile_t : public generic_proc_t
  {
    action_t* dot;
    action_t* damage;

    rotbloom_missile_t( const special_effect_t& effect ) : generic_proc_t( effect, "rotbloom_missile", 1286533 )
    {
      // set up the dot
      dot = create_proc_action<generic_proc_t>( "rotbloom", effect, 1286135 );
      auto dot_ticks = dot->dot_duration / dot->base_tick_time;
      dot->base_td = effect.driver()->effectN( 1 ).average( effect ) / dot_ticks;
      dot->base_multiplier *= role_mult( effect );

      // set up the remaining damage
      damage = create_proc_action<generic_proc_t>( "rotbloom_damage", effect, 1286316 );
      damage->base_multiplier *= effect.driver()->effectN( 2 ).percent();

      // set up reporting
      dot->dual = damage->dual = true;
      stats = dot->stats;
      damage->stats = dot->stats;
      dot->stats->action_list.push_back( this );
      dot->stats->action_list.push_back( damage );
    }

    void impact( action_state_t* state ) override
    {
      generic_proc_t::impact( state );

      if ( auto target_dot = dot->find_dot( state->target ); target_dot && target_dot->is_ticking() )
        damage->execute_on_target( state->target, target_dot->tick_damage_over_remaining_time() );
      else
        dot->execute_on_target( state->target );
    }
  };

  effect.execute_action = create_proc_action<rotbloom_missile_t>( "rotbloom_missile", effect );

  effect.player->callbacks.register_callback_trigger_function(
    effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
    []( auto, const auto&, auto, action_state_t* s, auto ) {
      return dbc::has_common_school( s->action->get_school(), SCHOOL_NATURE );
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1285139 driver
// 1285161 shield
// 1285163 aoe
void rotmires_sporeheart( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Shield is assumed to apply immediately and will only burst when depleted by incoming damage. "
    "What types of triggers can proc the shield has not been verified." );

  struct protective_toadstool_buff_t : public absorb_buff_t
  {
    action_t* damage;

    protective_toadstool_buff_t( const special_effect_t& e )
      : absorb_buff_t( e.player, "protective_toadstools", e.player->find_spell( 1285161 ) )
    {
      damage = create_proc_action<generic_proc_t>( "bursting_toadstools", e, 1285163 );
      damage->base_dd_min = damage->base_dd_max = e.driver()->effectN( 3 ).average( e );
      damage->base_multiplier *= role_mult( e );
      damage->aoe = -1;

      set_default_value( e.driver()->effectN( 2 ).average( e ) );
    }

    void absorb_used( double, player_t* t ) override
    {
      if ( current_value <= 0 && t )
        damage->execute_on_target( t );
    }
  };

  effect.custom_buff = make_buff<protective_toadstool_buff_t>( effect );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1307906 crit driver
// 1307910 crit buff
// 1307923 mast driver
// 1307922 mast buff
// 1307928 haste driver
// 1307927 haste buff
void venomcursed( special_effect_t& effect )
{
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.trigger() )
    ->add_stat_from_effect( 1, effect.driver()->effectN( 1 ).average( effect ) )
    ->add_stat_from_effect( 2, effect.driver()->effectN( 2 ).average( effect ) );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1317582 Ascendace (random stat) driver
// 1317581 Ascendace (random stat) buff
void venomcursed_ascendance( special_effect_t& effect )
{
  struct venomcursed_ascendance_cb_t : public dbc_proc_callback_t
  {
    stat_buff_t* buff;
    double pos_value;
    double neg_value;

    venomcursed_ascendance_cb_t( const special_effect_t& e )
      : dbc_proc_callback_t( e.player, e ),
        pos_value( e.driver()->effectN( 1 ).average( e ) ),
        neg_value( e.driver()->effectN( 2 ).average( e ) )
    {
      // Because the buff pandemics, we can't use create_all_stat_buffs and must instead utilize a single buff with
      // hacked execute using update_player_buff_stat and directly stat amount manipulation.
      buff = create_buff<stat_buff_t>( e.player, e.trigger() )
        ->add_stat_from_effect( 1, pos_value )
        ->add_stat_from_effect( 2, neg_value )
        ->add_stat_from_effect( 3, neg_value )
        ->add_stat_from_effect( 4, neg_value );
    }

    void ascendance_stat_change( stat_e stat, bool update )
    {
      for ( auto& s : buff->stats )
      {
        if ( update )
          buff->update_player_buff_stat( s, 0 );

        s.amount = s.stat == stat ? pos_value : neg_value;

        if ( update )
          buff->update_player_buff_stat( s, 1 );
      }
    }

    void execute( const spell_data_t*, player_t*, action_state_t* ) override
    {
      auto rng_stat = rng().range( buff->stats );

      if ( listener->sim->debug )
      {
        listener->sim->print_debug( "{} {} with stat: {}", *buff, buff->check() ? "refreshes" : "procs",
                                    util::stat_type_abbrev( rng_stat.stat ) );
      }

      // update stat amounts if the randomly chosen stat is not already positive
      if ( rng_stat.amount != pos_value )
        ascendance_stat_change( rng_stat.stat, buff->check() );

      buff->trigger();
    }
  };

  new venomcursed_ascendance_cb_t( effect );
}

// voidweaver's vestments
// leggings of palpable terror
// aberrant commander's gauntlets
// corroded hulk's skullcap
// 1310208 driver
// 1310209 damage
void void_eruption( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "{}: Damage is assumed to not be split amongst targets hit.", effect.item->full_name() );

  // assumed to not split so use generic_proc_t and just set aoe = -1;
  auto damage = create_proc_action<generic_proc_t>( "void_eruption", effect, 1310209 );
  damage->aoe = -1;
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  // Bug: The "If you are Venomcursed" damage bonus is currently not applied in game, neither with a venomcursed item
  // equipped nor while a venomcursed buff is active. Damage matches the tooltip value in both cases.
  if ( !effect.player->bugs )
  {
    // TODO: It's undetermined what the criteria are for the 15% damage bonus to apply.
    // It's assumed to apply permanently if a venomcursed item is equipped.
    // TODO: generalize this into unique_gear.cpp if other item bonus tags need similar checks
    for ( const auto& item : effect.player->items )
    {
      for ( auto bonus_id : item.parsed.bonus_id )
      {
        for ( const auto& bonus_entry : effect.player->dbc->item_bonus( bonus_id ) )
        {
          if ( bonus_entry.type == ITEM_BONUS_DESC && bonus_entry.value_1 == 14447 )
          {
            effect.player->sim->print_debug( "{} venomcursed item '{} ({})' found.", *effect.player, item.name(),
                                             item.parsed.data.id );
            damage->base_multiplier *= 1.0 + effect.driver()->effectN( 2 ).percent();
            goto create_callback;
          }
        }
      }
    }
  }

create_callback:
  effect.execute_action = damage;

  new dbc_proc_callback_t( effect.player, effect );
}

// band of the swarmcaller
// 1310082 driver
// 1310083 missile
// 1310088 damage
void call_the_swarm( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
    "Band of the Swarmcaller: Damage is assumed to not be split amongst targets hit." );

  // The driver no longer links to the missile in spell data.
  auto missile = create_proc_action<generic_proc_t>( "call_the_swarm", effect, effect.player->find_spell( 1310083 ) );

  // assumed to not split so use generic_proc_t and just set aoe = -1;
  // possible 5 target DR based on driver effect#2?
  auto damage =
    create_proc_action<generic_proc_t>( "acidbrood_scourge", effect, missile->data().effectN( 1 ).trigger() );
  damage->aoe = -1;
  damage->base_dd_min = damage->base_dd_max = effect.driver()->effectN( 1 ).average( effect );
  damage->base_multiplier *= role_mult( effect );

  missile->dual = true;
  missile->impact_action = damage;
  missile->stats = damage->stats;  // report the damage only
  damage->stats->action_list.push_back( missile );

  effect.execute_action = missile;

  new dbc_proc_callback_t( effect.player, effect );
}
}  // namespace armors

namespace sets
{
// 1244005 driver
// 1259297 coeff
// 1259504 shiv missile
// 1259264 shiv direct damage
// 1259503 crystal missile
// 1259273 crystal aoe damage
// 1259508 tonic missile
// 1259276 tonic heal
namespace
{
template <typename T, typename U>
action_t* create_mrm_action( std::string n, const special_effect_t& e, unsigned id, double a )
{
  auto missile = create_proc_action<U>( n + "_missile", e, id );
  auto impact = create_proc_action<T>( n, e, missile->data().effectN( 1 ).trigger() );
  impact->base_dd_min = impact->base_dd_max = a;
  missile->dual = true;
  missile->impact_action = impact;
  missile->stats = impact->stats;  // report the damage only
  impact->stats->action_list.push_back( missile );

  return missile;
}
}  // namespace

void murder_row_materials( special_effect_t& effect )
{
  auto equip = find_special_effects( effect.player, 1259297 );
  assert( !equip.empty() && "Murder Row Materials missing equip effect" );

  double shiv_amount = 0;
  double crystal_amount = 0;
  double tonic_amount = 0;

  range::for_each( equip, [ & ]( auto e ) {
    shiv_amount += e->driver()->effectN( 1 ).average( *e );
    crystal_amount += e->driver()->effectN( 2 ).average( *e );
    tonic_amount += e->driver()->effectN( 3 ).average( *e );
  } );

  auto shiv = create_mrm_action<generic_proc_t, generic_proc_t>(
    "murder_row_shiv", effect, 1259504, shiv_amount );

  auto crystal = create_mrm_action<generic_aoe_proc_t, generic_proc_t>(
    "slightlystabilized_arcanocrystal", effect, 1259503, crystal_amount );
  auto crystal_impact = static_cast<generic_aoe_proc_t*>( crystal->impact_action );
  crystal_impact->split_aoe_damage = crystal_impact->aoe_damage_increase = false;

  auto tonic = create_mrm_action<generic_heal_t, generic_heal_t>(
    "emergency_healing_tonic", effect, 1259508, tonic_amount );

  effect.proc_flags2_ = PF2_CRIT;
  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ shiv, crystal, tonic ]( auto, auto, player_t* t, auto ) {
      if ( !t->is_enemy() )
      {
        tonic->execute_on_target( t );
      }
      else
      {
        if ( crystal->target_list().size() > 1 )
          crystal->execute_on_target( t );
        else
          shiv->execute_on_target( t );
      }
    } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1244021 driver
// 1258885 vers
// 1258886 mast
// 1258887 haste
// 1258890 crit
void root_wardens_regalia( special_effect_t& effect )
{
  // driver does not have SX_SCALE_ILEVEL so average() scales from player level
  auto stat_amount = effect.driver()->effectN( 1 ).average( effect );

  std::vector<stat_buff_t*> buffs;

  for ( auto id : { 1258885, 1258886, 1258887, 1258890 } )
  {
    auto _b = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( id ) )
      ->add_stat_from_effect_type( A_MOD_RATING, stat_amount );
    buffs.push_back( _b );
  }

  effect.player->callbacks.register_callback_execute_function(
    effect.spell_id, [ buffs ]( const dbc_proc_callback_t* cb, auto, auto, auto ) {
      cb->rng().range( buffs )->trigger();
    } );

  new dbc_proc_callback_t( effect.player, effect );
};

// Voidlight Bindings
// 1281574 Set Driver
// 1281581 Equip
// 1281580 Area Trigger
// 1281579 Damage
void voidlight_bindings( special_effect_t& effect )
{
  auto equip = find_special_effects( effect.player, 1281581 );
  assert( !equip.empty() && "Voidlight Bindings missing equip effect" );

  auto damage = create_proc_action<generic_aoe_proc_t>( "twilight_barrage", effect, 1281579 );

  range::for_each( equip, [ damage ]( auto e ) {
    damage->base_dd_min += e->driver()->effectN( 1 ).average( *e );
    damage->base_dd_max += e->driver()->effectN( 1 ).average( *e );
  } );

  // No Role multiplier currently
  //damage->base_multiplier *= role_mult( effect );

  effect.execute_action = damage;
  new dbc_proc_callback_t( effect.player, effect );
}

// Umbra-Weaver's Portent
// 253819 Driver
// 1290152 Equip Driver
// 253826 Mastery Buff
void umbral_shift( special_effect_t& effect)
{
  auto equip = find_special_effects( effect.player, 1290152 );
  assert( !equip.empty() && "Umbra-Weaver's Portent missing equip effect" );

  auto buff = effect.driver()->effectN( 1 ).trigger();
  auto stat_buff = create_buff<stat_buff_t>( effect.player, buff );

  const bool has_3pc = effect.player->sets->has_set_bonus(
    effect.player->specialization(), MID_UWP, B3 );

  // 3pc is required for the buff to grant mastery
  if ( has_3pc )
  {
    range::for_each( equip, [ stat_buff ]( auto effect ) {
        auto stat_coeff = effect->driver()->effectN( 2 ).average( *effect );
        stat_buff->add_stat_from_effect_type( A_MOD_RATING, stat_coeff );
      } );
  }

  effect.custom_buff = stat_buff;
  new dbc_proc_callback_t( effect.player, effect );
}

// 1241262 driver
// 1241227 coeff (unused?)
// 1241289 buff
void arcanoweave_trappings( special_effect_t& effect )
{
  effect.player->sim->error(
    UNVERIFIED_VALUE,
    "Arcanoweave Trappings: How the buff value scales with item level is unknown. "
    "Currently implemented to scale off player level and values have not been verified in-game." );

  struct arcanoweave_trappings_t : public stat_buff_t
  {
    rng::truncated_gauss_t interval;

    arcanoweave_trappings_t( player_t* p, std::string_view n, const spell_data_t* s )
      : stat_buff_t( p, n, s ),
        interval( p->midnight_opts.arcanoweave_trappings_update_interval,
                  p->midnight_opts.arcanoweave_trappings_update_interval_stddev )
    {}
  };

  auto buff = create_buff<arcanoweave_trappings_t>( effect.player, effect.trigger() );

  effect.player->register_precombat_begin( [ buff ]( player_t* p ) {
    buff->trigger();

    make_repeating_event( *p->sim,
      [ p, buff ] { return p->rng().gauss( buff->interval ); },
      [ p, buff ] {
        if ( p->rng().roll( p->midnight_opts.arcanoweave_trappings_uptime ) )
          buff->trigger();
        else
          buff->expire();
      } );
  } );
}

// 1270977 driver
// 1270985 buff
void sunfire_silk_trappings( special_effect_t& effect )
{
  effect.player->sim->error(
    UNVERIFIED_VALUE,
    "Sunfire Silk Trappings: How the buff value scales with item level is unknown. "
    "Currently implemented to scale off player level and values have not been verified in-game." );

  struct sunfire_silk_trappings_t : public stat_buff_t
  {
    rng::truncated_gauss_t interval;

    sunfire_silk_trappings_t( player_t* p, std::string_view n, const spell_data_t* s )
      : stat_buff_t( p, n, s ),
        interval( p->midnight_opts.sunfire_silk_trappings_update_interval,
                  p->midnight_opts.sunfire_silk_trappings_update_interval_stddev )
    {}
  };

  auto buff = create_buff<sunfire_silk_trappings_t>( effect.player, effect.trigger() );

  effect.player->register_precombat_begin( [ buff ]( player_t* p ) {
    buff->trigger();

    make_repeating_event( *p->sim,
      [ p, buff ] { return p->rng().gauss( buff->interval ); },
      [ p, buff ] {
        if ( p->rng().roll( p->midnight_opts.sunfire_silk_trappings_uptime ) )
          buff->trigger();
        else
          buff->expire();
      } );
  } );
}
}  // namespace sets

namespace omnium
{
// Item level used for omnium coeff scaling spell 1288183
static constexpr unsigned OMNIUM_ITEM_LEVEL = 289;

// Rune of Critical Mass: 1324904 driver
struct critical_mass_spell_t
{
  unsigned core_driver_id;
  unsigned core_id;
  unsigned spell_id;
  bool orbs;
};

// Only the damage versions are modeled
static constexpr std::array<critical_mass_spell_t, 2> critical_mass_spells = { {
    { 1279599, 1286970, 1325140, false },  // Rune of Unleashed Fire damage
    { 1279596, 1286716, 1325431, true },   // Rune of Void-Touched Orbs damage
} };

// The spell's description variables multiply effect #2 by 3 ($fireAOEDmg = basePoints * s2 * 3)
static constexpr double CRITICAL_MASS_MULT = 3.0;

struct rune_of_echoes_debuff_t : public buff_t
{
  double accumulator;
  action_t* echo;

  rune_of_echoes_debuff_t( actor_pair_t pair, std::string_view n, const spell_data_t* s, action_t* d )
    : buff_t( pair, n, s ), accumulator( 0 ), echo( d )
  {}

  void reset() override
  {
    buff_t::reset();
    accumulator = 0;
  }

  void start( int s, double v, timespan_t d ) override
  {
    buff_t::start( s, v, d );
    accumulator = 0;
  }

  void expire_override( int s, timespan_t d ) override
  {
    buff_t::expire_override( s, d );
    if ( accumulator > 0 )
    {
      echo->execute_on_target( player, accumulator );
      accumulator = 0;
    }
  }
};

template <typename BASE>
struct lingering_rune_t : public BASE
{
  bool has_echoes;
  double echo_coeff;
  action_t* echo;

  lingering_rune_t( const special_effect_t& e, std::string_view n, const spell_data_t* s, bool ech, double coef,
                    action_t* d )
    : BASE( e, n, s ), has_echoes( ech ), echo_coeff( coef ), echo( d )
  {
    if ( has_echoes )
      BASE::target_debuff = e.player->find_spell( 1289063 );
  }

  buff_t* create_debuff( player_t* t ) override
  {
    auto debuff = buff_t::find( t, "rune_of_echoes_debuff" );

    if ( !debuff )
    {
      debuff = make_buff<rune_of_echoes_debuff_t>( actor_pair_t( t, BASE::player ), "rune_of_echoes_debuff",
                                                   BASE::target_debuff, echo );
    }

    return debuff;
  }

  void tick( dot_t* d ) override
  {
    BASE::tick( d );
    if ( !has_echoes )
      return;

    rune_of_echoes_debuff_t* debuff = debug_cast<rune_of_echoes_debuff_t*>( BASE::get_debuff( d->target ) );
    if ( debuff->check() )
      debuff->accumulator += d->state->result_amount * echo_coeff;
  }
};

template <typename BASE>
struct omnium_core_rune_t : public BASE
{
  const spell_data_t* coeff;
  double dmg_coeff;
  double stat_coeff;
  bool has_echoes;
  double echo_coeff;
  action_t* echo;

  omnium_core_rune_t( const special_effect_t& e, std::string_view n, unsigned id )
    : BASE( e, n, id ),
      coeff( e.driver()->effectN( 2 ).trigger() ),
      dmg_coeff( std::floor( coeff->effectN( 1 ).average_no_item( BASE::player, OMNIUM_ITEM_LEVEL ) ) * 0.01 ),
      stat_coeff( std::floor( coeff->effectN( 3 ).average_no_item( BASE::player, OMNIUM_ITEM_LEVEL ) ) * 0.01 ),
      has_echoes( false ),
      echo_coeff( 0 ),
      echo( nullptr )
  {
    constexpr bool heal = std::is_base_of_v<heal_t, BASE>;

    if ( heal )
      BASE::name_str_reporting = "Heal";

    BASE::base_dd_min = BASE::base_dd_max = dmg_coeff * BASE::data().effectN( 2 ).base_value();

    has_echoes = find_special_effect( e.player, 1279616 ) != nullptr;
    if ( has_echoes )
    {
      BASE::target_debuff = e.player->find_spell( 1289063 );

      echo              = create_proc_action<BASE>( fmt::format( "{}_echo", n ), e, heal ? 1303071 : 1303048 );
      echo->base_dd_min = echo->base_dd_max = 1.0;  // actual value is determined by accumulator
      echo->name_str_reporting              = "rune_of_echoes";
      echo_coeff                            = e.player->find_spell( 1279616 )->effectN( 1 ).percent();
      if( !echo->stats->parent )
        BASE::add_child( echo );
    }

    // Rune of Lingering: 1287555 driver, 1287663 dot, 1287665 hot
    if ( find_special_effect( e.player, 1287555 ) )
    {
      auto name = fmt::format( "{}_lingering", n );
      auto dot  = create_proc_action<lingering_rune_t<BASE>>(
          name, e, name, heal ? e.player->find_spell( 1287665 ) : e.player->find_spell( 1287663 ), has_echoes,
          echo_coeff, echo );

      dot->base_td = dmg_coeff * dot->data().effectN( 2 ).base_value() / dot->dot_duration.value().total_seconds();
      dot->name_str_reporting = "rune_of_lingering";
      if ( !dot->stats->parent )
        BASE::add_child( dot );

      BASE::impact_action = dot;

      // Rune of Residual Energy: 1279615 driver
      if ( auto residual = find_special_effect( e.player, 1279615 ) )
        dot->base_multiplier *= 1.0 + residual->driver()->effectN( 1 ).percent();
    }

    // Rune of Overload: 1279614 driver
    if ( auto overload = find_special_effect( e.player, 1279614 ) )
      BASE::base_multiplier *= 1.0 + overload->driver()->effectN( 1 ).percent();
  }

  buff_t* create_debuff( player_t* t ) override
  {
    auto debuff = buff_t::find( t, "rune_of_echoes_debuff" );

    if ( !debuff )
    {
      debuff = make_buff<rune_of_echoes_debuff_t>( actor_pair_t( t, BASE::player ), "rune_of_echoes_debuff",
                                                   BASE::target_debuff, echo );
    }

    return debuff;
  }

  void impact( action_state_t* s ) override
  {
    BASE::impact( s );

    if ( !has_echoes )
      return;

    rune_of_echoes_debuff_t* debuff = debug_cast<rune_of_echoes_debuff_t*>( BASE::get_debuff( s->target ) );
    // TODO: is the accumulator value increased on the initial hit?
    if ( !debuff->check() )
      debuff->trigger();
    else
      debuff->accumulator += s->result_amount * echo_coeff;
  }
};

stat_buff_t* create_omnium_stat_buff( const special_effect_t& effect )
{
  const spelleffect_data_t& coeff_effect = effect.driver()->effectN( 2 ).trigger()->effectN( 3 );
  const double stat_coefficient = std::floor( coeff_effect.average_no_item( effect.player, OMNIUM_ITEM_LEVEL ) ) * 0.01;

  const std::array<std::pair<unsigned, unsigned>, 4> runes = { {
      { 1279613, 1287770 },  // Rune of the Versatile Warrior
      { 1279612, 1287771 },  // Rune of Masterful Cunning
      { 1279610, 1287774 },  // Rune of Burning Haste
      { 1279609, 1287772 },  // Rune of Critical Power
  } };

  double empower_mult = 1.0;
  if ( auto empower = find_special_effect( effect.player, 1324888 ) )
    empower_mult += empower->driver()->effectN( 1 ).percent();

  for ( const auto& [ driver_id, buff_id ] : runes )
  {
    if ( !find_special_effect( effect.player, driver_id ) )
      continue;

    auto buff = create_buff<stat_buff_t>( effect.player, effect.player->find_spell( buff_id ) );
    buff->set_stat_from_effect_type( A_MOD_RATING,
                                     stat_coefficient * buff->data().effectN( 2 ).base_value() * empower_mult );
    return buff;
  }

  return nullptr;
}

// 1279599 driver
// 1286970 damage
// 1263002 heal
void rune_of_unleashed_fire( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
                             "Rune of Unleashed Fire: Procs are assumed to target the same unit that triggered them. "
                             "Procs triggered by damage are assumed to proc damage. "
                             "Procs triggered by healing/aura are assumed to proc heal." );

  auto damage = create_proc_action<omnium_core_rune_t<generic_proc_t>>( "rune_of_unleashed_fire", effect, 1286970 );
  auto heal = create_proc_action<omnium_core_rune_t<generic_heal_t>>( "rune_of_unleashed_fire_heal", effect, 1263002 );
  auto buff = create_omnium_stat_buff( effect );
  auto callback = [ damage, heal, buff ]( auto, auto, player_t* t, auto ) {
    if ( buff )
      buff->trigger();

    if ( t->is_enemy() )
      damage->execute_on_target( t );
    // Does not trigger the heal on the players pets. Instead execute damage on the first non-sleeping target in the
    // players target list. Might be worth exploring if we can get the players last target to trigger this on instead.
    else if ( t->is_pet() && !t->sim->target_non_sleeping_list.empty() )
      damage->execute_on_target( t->sim->target_non_sleeping_list[ 0 ] );
    else
      heal->execute_on_target( t );
  };

  effect.player->callbacks.register_callback_execute_function( effect.spell_id, callback );
  effect.proc_flags2_ = PF2_ALL_HIT;

  new dbc_proc_callback_t( effect.player, effect );
}

// 1279596 driver
// 1286690 orb1?
// 1286716 damage
// 1286721 heal
// 1287255 orb2?
// 1287256 orb3?
// 1287257 orb4?
// 1287258 orb5?
// 1287425 orb counter/driver
void rune_of_voidtouched_orbs( special_effect_t& effect )
{
  effect.player->sim->error(
      UNVERIFIED_IMPLEMENTATION,
      "Rune of Voidtouched Orbs: Orbs are assumed to proc on hit and require a damage/healing amount. "
      "Procs are assumed to target the same unit that triggered them. "
      "All procs are assumed to fire individually at the same time when triggered. "
      "Orbs are assumed to stack while out of combat." );

  auto damage = create_proc_action<omnium_core_rune_t<generic_proc_t>>( "rune_of_voidtouched_orbs", effect, 1286716 );

  auto heal =
      create_proc_action<omnium_core_rune_t<generic_heal_t>>( "rune_of_voidtouched_orbs_heal", effect, 1286721 );

  auto buff = create_omnium_stat_buff( effect );

  // create orb buff & periodic trigger
  auto orb_buff = create_buff( effect.player, effect.trigger() );
  auto period   = effect.driver()->effectN( 1 ).period();

  effect.player->register_precombat_begin( [ orb_buff, period ]( player_t* p ) {
    orb_buff->trigger( orb_buff->max_stack() );
    make_event( *p->sim, p->rng().range( 1_ms, period ), [ orb_buff, period ] {
      orb_buff->trigger();
      make_repeating_event( *orb_buff->sim, period, [ orb_buff ] { orb_buff->trigger(); } );
    } );
  } );

  // create damage/heal callback
  auto orb          = new special_effect_t( effect.player );
  orb->name_str     = "rune_of_voidtouched_orbs";
  orb->spell_id     = effect.trigger()->id();
  orb->proc_flags2_ = PF2_ALL_HIT;  // TODO: confirm
  effect.player->special_effects.push_back( orb );

  effect.player->callbacks.register_callback_trigger_function(
      orb->spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
      []( auto, const auto&, auto, action_state_t* s, auto ) {
        return s && s->result_amount > 0.0;  // TODO: confirm only trigger on hits that do damage/healing
      } );

  effect.player->callbacks.register_callback_execute_function(
      orb->spell_id, [ orb_buff, damage, heal, buff ]( auto, auto, player_t* t, auto ) {
        auto stacks = orb_buff->check();
        orb_buff->expire();

        if ( buff )
          buff->trigger();

        while ( stacks-- )
        {
          if ( t->is_enemy() )
            damage->execute_on_target( t );
          else
            heal->execute_on_target( t );
        }
      } );

  auto orb_cb = new dbc_proc_callback_t( effect.player, *orb );
  orb_cb->activate_with_buff( orb_buff );
}

// 1324904 driver
// 1325140 unleashed fire damage
// 1325431 void-touched orbs damage
void rune_of_critical_mass( special_effect_t& effect )
{
  for ( const auto& cm : critical_mass_spells )
  {
    auto core = find_special_effect( effect.player, cm.core_driver_id );
    if ( !core )
      continue;

    const spelleffect_data_t& coeff_effect = core->driver()->effectN( 2 ).trigger()->effectN( 1 );
    const double coeff = std::floor( coeff_effect.average_no_item( effect.player, OMNIUM_ITEM_LEVEL ) ) * 0.01;

    // The damage is split evenly amongst enemies hit, and the total goes up 30% per extra target like other generic
    // AOE procs. The tooltip doesn't mention this scaling.
    const unsigned orbs =
        cm.orbs ? as<unsigned>( std::max( 1, effect.player->find_spell( 1325431 )->effectN( 1 ).misc_value1() ) ) : 1;

    auto action         = create_proc_action<generic_aoe_proc_t>( "rune_of_critical_mass", effect, cm.spell_id );
    action->base_dd_min = action->base_dd_max =
        coeff * CRITICAL_MASS_MULT * action->data().effectN( 2 ).base_value() / orbs;

    effect.execute_action = action;
    effect.set_can_proc_from_procs( true );
    effect.set_can_only_proc_from_class_abilities( false );

    // Only the core rune's own damage rolls the proc, not the player's abilities
    effect.player->callbacks.register_callback_trigger_function(
        effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
        [ id = cm.core_id ]( auto, const auto&, auto, action_state_t* s, auto ) {
          return s && s->action->data().id() == id;
        } );

    // Each orb is its own hit, all assumed to land at the same time
    if ( orbs > 1 )
    {
      auto callback = [ action, orbs ]( auto, auto, player_t* t, auto ) {
        for ( unsigned i = 0; i < orbs; i++ )
          action->execute_on_target( t );
      };

      effect.player->callbacks.register_callback_execute_function( effect.spell_id, callback );
    }

    new dbc_proc_callback_t( effect.player, effect );
    return;
  }
}
}  // namespace omnium

namespace bite_of_zuljan
{
struct venomfang_t : public generic_proc_t
{
  action_t* venomfang_burst;

  venomfang_t( const special_effect_t& effect )
    : generic_proc_t( effect, "venomfang", effect.player->find_spell( 1306635 ) ), venomfang_burst( nullptr )
  {
    base_td = effect.driver()->effectN( 1 ).average( effect );
    base_td_multiplier *= role_mult( effect );
    dot_max_stack                = 1;  // Override Max Stacks to 1, this behavior is handled by the asyncronous debuff
    venomfang_burst              = create_proc_action<generic_proc_t>( "venomfang_burst", effect, 1306639 );
    venomfang_burst->base_dd_min = venomfang_burst->base_dd_max = effect.driver()->effectN( 2 ).average( effect );
    venomfang_burst->base_multiplier *= role_mult( effect );
    add_child( venomfang_burst );
  }

  double composite_ta_multiplier( const action_state_t* s ) const override
  {
    double m = generic_proc_t::composite_ta_multiplier( s );

    if ( auto debuff = find_debuff( s->target ) )
      m *= debuff->check();
    else
      m = 0.0;

    return m;
  }

  buff_t* create_debuff( player_t* t ) override
  {
    return make_buff<buff_t>( actor_pair_t( t, player ), "venomfang_debuff", &data() )
        ->set_activated( true )
        ->set_duration( data().duration() + 1_ms )  // Extra 1ms to avoid expiration before next tick
        ->set_stack_change_callback( [ & ]( buff_t* b, int old_, int new_ ) {
          if ( old_ > new_ )
            venomfang_burst->execute_on_target( b->player );
        } );
  }

  void execute() override
  {
    generic_proc_t::execute();
    get_debuff( execute_state->target )->trigger();
  }
};

// Zul'jin's Guillotine Technique
// 1291728 Driver
// 1306604 Damage
// 1306624 Perfected Guillotine
void zuljins_guillotine_technique( special_effect_t& effect )
{
  struct guillotine_t : public generic_proc_t
  {
    double mul_per_hp_pct;

    guillotine_t( const special_effect_t& e, std::string_view n, const spell_data_t* s )
      : generic_proc_t( e, n, s ), mul_per_hp_pct( e.driver()->effectN( 2 ).percent() )
    {
      base_dd_min = base_dd_max = e.driver()->effectN( 1 ).average( e );
      base_multiplier *= role_mult( e );
      if ( e.player->sets->has_set_bonus( e.player->specialization(), MID_BOZ, B2 ) )
      {
        auto bite_of_zuljan_driver        = find_special_effect( e.player, 1291726 );
        // Currently set to 100% of the base damage of the original proc, but wiring the spell data in case this changes.
        base_dd_min *= bite_of_zuljan_driver->driver()->effectN( 2 ).percent();
        base_dd_max *= bite_of_zuljan_driver->driver()->effectN( 2 ).percent();

        // Venomfang
        auto venomfang_driver               = find_special_effect( e.player, 1291718 );
        auto venomfang                      = create_proc_action<venomfang_t>( "venomfang", *venomfang_driver );
        impact_action                       = venomfang;
      }
    }

    double composite_target_multiplier( player_t* target ) const override
    {
      double m = generic_proc_t::composite_target_multiplier( target );

      m *= 1.0 + mul_per_hp_pct * ( 100 - target->health_percentage() );

      return m;
    }
  };

  std::string_view name = "guillotine";
  const spell_data_t* spell = effect.player->find_spell( 1306604 );
  if ( effect.player->sets->has_set_bonus( effect.player->specialization(), MID_BOZ, B2 ) )
  {
    name = "perfected_guillotine";
    spell = effect.player->find_spell( 1306624 );
  }

  effect.execute_action = create_proc_action<guillotine_t>( name, effect, spell );
  new dbc_proc_callback_t( effect.player, effect );
}

void venomfang( special_effect_t& effect )
{
  effect.execute_action = create_proc_action<venomfang_t>( "venomfang", effect );
  new dbc_proc_callback_t( effect.player, effect );
}
}  // namespace bite_of_zuljan
namespace fabled
{

// 1328946 Driver
void readiness( special_effect_t& effect )
{
  for ( auto action : effect.player->action_list )
  {
    if ( action->item && action->cooldown &&
         ( action->item->slot == slot_e::SLOT_TRINKET_1 || action->item->slot == slot_e::SLOT_TRINKET_2 ) )
    {
      effect.player->sim->print_debug( "{} {} item recharge rate modified by {}% by {}", effect.player->name(), *action,
                                       effect.driver()->effectN( 1 ).base_value(), *effect.driver() );

      action->base_recharge_rate_multiplier /= 1.0 + effect.driver()->effectN( 1 ).percent();
      action->cooldown->adjust_recharge_multiplier();
      continue;
    }

    for ( size_t i = 1; i <= effect.driver()->effect_count(); i++ )
    {
      const auto& eff = effect.driver()->effectN( i );

      if ( eff.type() != E_APPLY_AURA )
        continue;

      bool is_cdr = ( eff.subtype() == A_MOD_CHARGE_RECHARGE_RATE || eff.subtype() == A_MOD_RECHARGE_RATE ||
                      eff.subtype() == A_MOD_RECHARGE_RATE_LABEL );

      if ( !is_cdr )
        continue;

      if ( action->data().affected_by_all( eff ) && action->cooldown )
      {
        effect.player->sim->print_debug( "{} {} recharge rate modified by {}% by {}", effect.player->name(), *action,
                                         eff.base_value(), eff );
        action->base_recharge_rate_multiplier /= 1.0 + eff.percent();
        action->cooldown->adjust_recharge_multiplier();
      }
    }
  }
}

// 1328806 Driver
// 1328807 Buff
void chronosurge( special_effect_t& effect )
{
  effect.player->sim->error( UNVERIFIED_IMPLEMENTATION,
      "Chronosurge: Exact proc behaviour for Chronosurge is currently unverified. Current implementation overrides the default proc flags to only trigger from successful casts." );

  effect.proc_flags_  = PF_CAST_SUCCESSFUL;
  effect.proc_flags2_ = PF2_ALL_CAST;
  effect.custom_buff = create_buff<stat_buff_t>( effect.player, effect.driver()->effectN( 1 ).trigger() )
                           ->add_stat_from_effect_type( A_MOD_RATING, effect.driver()->effectN( 1 ).average( effect ) );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1328805 Driver
// 1329517 Damage/Heal
void critical_overpower( special_effect_t& effect )
{
  effect.proc_flags2_ = PF2_CRIT;
  auto dmg  = create_proc_action<generic_proc_t>( "critical_overpower",      effect, effect.player->find_spell( 1329517 ) );
  auto heal = create_proc_action<generic_heal_t>( "critical_overpower_heal", effect, effect.player->find_spell( 1329517 ) );

  effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ dmg, heal ]( dbc_proc_callback_t* e, const spell_data_t*, player_t* t, action_state_t* s ) {
        auto amount = s->result_amount * e->effect.driver()->effectN( 1 ).percent();
        if ( t->is_enemy() )
          dmg->execute_on_target( t, amount );
        else
          heal->execute_on_target( t, amount );
      } );

  new dbc_proc_callback_t( effect.player, effect );
}

// 1328804 Driver
// 1329460 Damage/Heal
void reaping( special_effect_t& effect )
{
  auto dmg  = create_proc_action<generic_proc_t>( "reaping",      effect, effect.player->find_spell( 1329460 ) );
  auto heal = create_proc_action<generic_heal_t>( "reaping_heal", effect, effect.player->find_spell( 1329460 ) );

  effect.proc_flags2_ = PF2_ALL_HIT;

  effect.player->callbacks.register_callback_trigger_function(
      effect.spell_id, dbc_proc_callback_t::trigger_fn_type::CONDITION,
      []( dbc_proc_callback_t* e, const proc_data_t&, player_t* t, action_state_t*, proc_trigger_type_e ) {
        return t->health_percentage() <= e->effect.driver()->effectN( 1 ).base_value();
      } );

  effect.player->callbacks.register_callback_execute_function(
      effect.spell_id, [ dmg, heal ]( dbc_proc_callback_t* e, const spell_data_t*, player_t* t, action_state_t* s ) {
        auto is_dmg = t->is_enemy();
        auto hit_fraction = e->effect.driver()->effectN( is_dmg ? 2 : 3 ).percent();
        auto amount = s->result_amount * hit_fraction;

        if ( is_dmg )
          dmg->execute_on_target( t, amount );
        else
          heal->execute_on_target( t, amount );
      } );

  new dbc_proc_callback_t( effect.player, effect );
}

}  // namespace fabled

void register_special_effects()
{
  // NOTE: use unique_gear:: namespace for static consumables so we don't activate them with enable_all_item_effects
  // Food
  unique_gear::register_special_effect( 1296432, consumables::selector_food( 1305154, true, 1.1 ) ); // amani cornucopia
  unique_gear::register_special_effect( 1259656, consumables::selector_food( 1232091, true ) ); // blooming feast
  unique_gear::register_special_effect( 1232919, consumables::selector_food( 1284619, true ) ); // champion's bento / flora frenzy / puffer plate / sweet-and-sour-skewers / venom-spiced cutlet
  unique_gear::register_special_effect( 1296434, consumables::selector_food( 1305151, true, 1.1 ) ); // feast of knowledge
  unique_gear::register_special_effect( 1296433, consumables::selector_food( 1305154, true, 1.1 ) ); // loa's gathering
  unique_gear::register_special_effect( 1259657, consumables::selector_food( 1232089, true ) ); // quel'dorei medley

  unique_gear::register_special_effect( 1232257, consumables::primary_food( 1232325, STAT_STR_AGI_INT, 2, 0.5 ) ); // bloom skewers
  unique_gear::register_special_effect( 1259658, consumables::primary_food( 1232585, STAT_STR_AGI_INT, 2 ) ); // harandar celebration
  unique_gear::register_special_effect( 1232917, consumables::primary_food( 1294727, STAT_STR_AGI_INT, 2 ) ); // impossibly royal roast / royal roast
  unique_gear::register_special_effect( 1232256, consumables::primary_food( 1232324, STAT_STR_AGI_INT, 2, 0.5 ) ); // mana-infused stew
  unique_gear::register_special_effect( 1259659, consumables::primary_food( 1232585, STAT_STR_AGI_INT, 2 ) ); // silvermoon parade
  unique_gear::register_special_effect( 1232488, consumables::primary_food( 1232407, STAT_STR_AGI_INT, 2, 0.7 ) ); // spellfire filet
  unique_gear::register_special_effect( 1232489, consumables::primary_food( 1232408, STAT_STR_AGI_INT, 2, 0.7 ) ); // twilight angler's medley

  unique_gear::register_special_effect( 1232902, consumables::secondary_food( 1219183, STAT_CRIT_RATING, STAT_NONE, 0.9 ) ); // arcano cutlets
  unique_gear::register_special_effect( 1232916, consumables::secondary_food( 1232501, STAT_VERSATILITY_RATING, STAT_NONE, 0.9 ) ); // braised blood hunter
  unique_gear::register_special_effect( 1232910, consumables::secondary_food( 1232492, STAT_VERSATILITY_RATING, STAT_NONE, 0.9 ) ); // buttered root crab
  unique_gear::register_special_effect( 1232915, consumables::secondary_food( 1232500, STAT_HASTE_RATING, STAT_NONE, 0.9 ) );  // crimson calamari
  unique_gear::register_special_effect( 1232903, consumables::secondary_food( 1219182, STAT_HASTE_RATING, STAT_NONE, 0.9 ) ); // fel-kissed filet
  unique_gear::register_special_effect( 1232901, consumables::secondary_food( 1283372, STAT_VERSATILITY_RATING, STAT_NONE, 0.7 ) ); // felberry figs
  unique_gear::register_special_effect( 1232909, consumables::secondary_food( 1232491, STAT_MASTERY_RATING, STAT_NONE, 0.9 ) ); // glitter skewers
  unique_gear::register_special_effect( 1232908, consumables::secondary_food( 1232493, STAT_HASTE_RATING, STAT_NONE, 0.9 ) ); // null and void plate
  unique_gear::register_special_effect( 1232907, consumables::secondary_food( 1232490, STAT_CRIT_RATING, STAT_NONE, 0.9 ) ); // sun-seared lumifin
  unique_gear::register_special_effect( 1232914, consumables::secondary_food( 1232490, STAT_CRIT_RATING, STAT_NONE, 0.9 ) ); // tasty smoked tetra
  unique_gear::register_special_effect( 1232906, consumables::secondary_food( 1219184, STAT_VERSATILITY_RATING, STAT_NONE, 0.9 ) ); // void-kissed fish rolls
  unique_gear::register_special_effect( 1232905, consumables::secondary_food( 1219185, STAT_MASTERY_RATING, STAT_NONE, 0.9 ) ); // warped wise wings

  unique_gear::register_special_effect( 1232481, consumables::secondary_food( 1233400, STAT_MASTERY_RATING, STAT_HASTE_RATING, 0.7 ) ); // bloodthistle-wrapped cutlets
  unique_gear::register_special_effect( 1232485, consumables::secondary_food( 1233404, STAT_MASTERY_RATING, STAT_CRIT_RATING, 0.7 ) ); // eversong pudding
  unique_gear::register_special_effect( 1232246, consumables::secondary_food( 1232316, STAT_MASTERY_RATING, STAT_HASTE_RATING, 0.5 ) ); // farstrider rations
  unique_gear::register_special_effect( 1232251, consumables::secondary_food( 1232318, STAT_MASTERY_RATING, STAT_CRIT_RATING, 0.5 ) ); // forager's medley
  unique_gear::register_special_effect( 1232486, consumables::secondary_food( 1233406, STAT_MASTERY_RATING, STAT_VERSATILITY_RATING, 0.7 ) ); // fried bloomtail
  unique_gear::register_special_effect( 1232483, consumables::secondary_food( 1233401, STAT_HASTE_RATING, STAT_CRIT_RATING, 0.7 ) ); // hearthflame supper
  unique_gear::register_special_effect( 1232249, consumables::secondary_food( 1232313, STAT_CRIT_RATING, STAT_HASTE_RATING, 0.5 ) ); // portable snack
  unique_gear::register_special_effect( 1232250, consumables::secondary_food( 1232317, STAT_VERSATILITY_RATING, STAT_HASTE_RATING, 0.5 ) ); // quick sandwich
  unique_gear::register_special_effect( 1232252, consumables::secondary_food( 1232320, STAT_MASTERY_RATING, STAT_VERSATILITY_RATING, 0.5 ) ); // silvermoon standard
  unique_gear::register_special_effect( 1232253, consumables::secondary_food( 1232321, STAT_CRIT_RATING, STAT_VERSATILITY_RATING, 0.5 ) ); // spiced biscuits
  unique_gear::register_special_effect( 1232484, consumables::secondary_food( 1233405, STAT_VERSATILITY_RATING, STAT_HASTE_RATING, 0.7 ) ); // sunwell delight
  unique_gear::register_special_effect( 1232487, consumables::secondary_food( 1233402, STAT_CRIT_RATING, STAT_VERSATILITY_RATING, 0.7 ) ); // wise tails

  // Flasks
  // Potions
  register_special_effect( 1236998, consumables::draught_of_rampant_abandon );
  register_special_effect( 1236994, consumables::potion_of_recklessness );
  register_special_effect( 1238443, consumables::potion_of_zealotry );
  set_min_version( "12.1.0" );
  register_special_effect( 1295132, consumables::liquid_luster, true );
  register_special_effect( 1295015, consumables::alluring_nostrum );
  reset_version_check();
  // Oils
  register_special_effect( { 1262056, 1262111 }, consumables::laced_zoomshots );
  register_special_effect( { 1237009, 1237012 }, consumables::smugglers_enchanted_edge );
  register_special_effect( { 1262120, 1262141 }, consumables::weighted_boomshots );
  // Enchants & gems
  register_special_effect( 1258209, enchants::powerful_eversong_diamond, false, true );
  register_special_effect( { 1236733, 1236734 }, enchants::strength_of_halazzi );
  register_special_effect( { 1236739, 1236740 }, enchants::flames_of_the_sindorei );
  register_special_effect( { 1236741, 1236742,    // Acuity of the Ren'dorei (Primary)
                             1236727, 1236728,    // Berserker's Rage (Haste)
                             1236712, 1236721,    // Arcane Mastery (Mastery)
                             1236724, 1236725,    // Janalai's Precision (Crit)
                             1236729, 1236730 },  // Worldsoul Tenacity (Vers)
                           enchants::stat_weapon_enchant );
  register_special_effect( { 1236700, 1236701 }, enchants::eyes_of_the_eagle, false, true );
  register_special_effect( { 1262295, 1262298 }, enchants::smugglers_lynxeye );
  register_special_effect( { 1262337, 1262339 }, enchants::farstriders_hawkeye );
  register_special_effect( { 1297651, 1297652 }, enchants::rite_of_the_hashey );
  // Embellishments & Tinkers
  register_special_effect( 1283697, embellishments::arcanoweave_lining );
  register_special_effect( 1241711, embellishments::sunfire_silk_lining );
  register_special_effect( 1244238, embellishments::devouring_banding );
  register_special_effect( 1259060, embellishments::blessed_pango_charm );
  register_special_effect( 1244276, embellishments::primal_spore_binding );
  register_special_effect( 1251906, embellishments::prismatic_focusing_iris );
  register_special_effect( 1251905, DISABLED_EFFECT );  // stabilizing gemstone bandolier
  register_special_effect( 1251815, embellishments::thalassian_phoenix_torque );
  register_special_effect( 1251902, embellishments::signet_of_azerothian_blessings );
  register_special_effect( 1251904, embellishments::loa_worshipers_band );
  register_special_effect( 1261968, embellishments::b0p_curator_of_booms );
  register_special_effect( 1246309, embellishments::b1p_scorcher_of_souls );
  set_min_version( "12.1.0" );
  register_special_effect( 1296982, embellishments::polished_ammolite );
  register_special_effect( 1296550, embellishments::snakeskin_lining );
  register_special_effect( 1296870, embellishments::adorned_fang );
  register_special_effect( 1297382, embellishments::hunters_ritual_stone );
  reset_version_check();

  // Darkmoon Trinkets & Embellishments
  register_special_effect( { 1245001, 1245053 }, darkmoon::blood );
  register_special_effect( { 1245055, 1245051 }, darkmoon::rot );
  register_special_effect( { 1245052, 1244254 }, darkmoon::void_ );
  register_special_effect( { 1245050, 1245054 }, darkmoon::hunt );
  // Trinkets
  register_special_effect( 1250599, trinkets::heart_of_the_wind );
  register_special_effect( 1250563, trinkets::kroluks_warbanner );
  register_special_effect( 1250602, trinkets::vessel_of_souls );
  register_special_effect( 1250582, trinkets::mark_of_light );
  register_special_effect( 1254640, trinkets::solarflare_prism );
  register_special_effect( 1250604, trinkets::sapling_of_the_dawnroot );
  register_special_effect( 1250580, trinkets::seed_of_the_devouring_wild );
  register_special_effect( 1259351, DISABLED_EFFECT );  // Seed of the Devouring Wild equip driver
  register_special_effect( 1250567, trinkets::idol_of_the_war_loa );
  register_special_effect( 1256896, trinkets::gaze_of_the_alnseer );
  register_special_effect( 1250564, trinkets::resonant_bellowstone );
  register_special_effect( 1256790, trinkets::undreamt_gods_oozing_vestige );
  register_special_effect( 1259633, trinkets::light_company_guidon );
  register_special_effect( 1251817, DISABLED_EFFECT );  // Light Company Guidon equip driver
  register_special_effect( 1251822, trinkets::heart_of_ancient_hunger );
  register_special_effect( { 1260592, 1265809 }, trinkets::plume_of_beloren ); // Radiant and Umbral Plume
  register_special_effect( { 1265806, 1265805 }, DISABLED_EFFECT ); // Radiant and Umbral Plume on use
  register_special_effect( 1253115, trinkets::sealed_chaos_urn );
  register_special_effect( 1253111, trinkets::lost_idol_of_the_hashey );
  register_special_effect( 1253110, trinkets::withered_saptors_paw );
  register_special_effect( 1259518, trinkets::shadow_of_the_empyrean_requiem );
  register_special_effect( 1250557, trinkets::void_execution_mandate );
  register_special_effect( 1250508, trinkets::emberwing_feather );
  register_special_effect( 1260266, trinkets::ranger_captains_iridescent_insignia );
  register_special_effect( 1260265, DISABLED_EFFECT ); // Ranger-Captain's Iridescent Insignia equip driver
  register_special_effect( 1250601, trinkets::eye_of_the_drowning_void );
  register_special_effect( 1254193, trinkets::latchs_crooked_hook );
  register_special_effect( 1255379, DISABLED_EFFECT );  // latch's crooked hook equip driver
  register_special_effect( 1250527, trinkets::lightspire_core );
  register_special_effect( 1280591, trinkets::magisters_alchemist_stone );
  register_special_effect( 1260459, trinkets::vaelgors_final_stare );
  register_special_effect( 1259293, DISABLED_EFFECT ); // Vaelgor's Final Stare equip driver
  register_special_effect( 1259314, trinkets::locuswalkers_ribbon);
  register_special_effect( 1259153, trinkets::wraps_of_cosmic_madness);
  register_special_effect( 1259103, DISABLED_EFFECT); // Wraps of the Cosmic Madness equip driver
  register_special_effect( 1253113, trinkets::voidreapers_libram );
  register_special_effect( 1258275, DISABLED_EFFECT );  // litany of lightblind wrath
  register_special_effect( 1250589, trinkets::crawling_plague );  // tumor of the swarm
  register_special_effect( 1250541, trinkets::echo_of_the_evercurse );  // soulcatcher's charm
  register_special_effect( 1250546, trinkets::mindpiercers_sigil );  // mindpiercer's sigil
  register_special_effect( 1258283, trinkets::litany_of_lightblind_wrath );  // litany of lightblind wrath on-use
  register_special_effect( 1258275, DISABLED_EFFECT );  // litany of lightblind wrath equip driver
  register_special_effect( 71563, trinkets::deadly_precision );  // nevermelting ice crystal on-use
  register_special_effect( 1272091, trinkets::crucible_of_erratic_energies );
  register_special_effect( 1253114, trinkets::evercollapsing_void_fissure );
  register_special_effect( 1255278, trinkets::tangle_of_vibrant_vines );
  register_special_effect( 1254752, trinkets::refueling_orb );
  register_special_effect( 1258535, trinkets::volatile_void_suffuser );
  register_special_effect( 1272693, trinkets::astalors_anguish_agitator );
  register_special_effect( 1272690, DISABLED_EFFECT ); // Astalors Anguish Agitator Passive Driver
  register_special_effect( { 1247568, 1247569, 1247570, 1247571 }, trinkets::drum_of_renewed_bonds );
  register_special_effect( 1247311, DISABLED_EFFECT ); // Drum of Renewed Bonds on use
  register_special_effect( 1253120, trinkets::glorious_crusaders_keepsake );
  register_special_effect( 1253112, trinkets::sylvan_wakrapuku );
  register_special_effect( 1260633, trinkets::gloomspattered_dreadscale );
  register_special_effect( 1260627, DISABLED_EFFECT );  // Gloom-Spattered Dreadscale Passive Driver
  register_special_effect( 1250588, trinkets::permafrost_essence );
  set_min_version( "12.0.7" );
  register_special_effect( 1284696, trinkets::sporelords_mycelium );
  set_min_version( "12.1.0" );
  register_special_effect( 1295058, trinkets::wavecallers_seastone );
  register_special_effect( 1293316, trinkets::vile_vial_of_volatile_venom );
  register_special_effect( 1295179, DISABLED_EFFECT );  // Vile Vial of Volatile Venom equip driver
  register_special_effect( 1297908, trinkets::font_of_venomous_rage );
  register_special_effect( 1297911, DISABLED_EFFECT );  // Font of Venomous Rage equip driver
  register_special_effect( 1292291, trinkets::gebbos_bottomless_bag );
  register_special_effect( 1295219, trinkets::fang_of_umbral_malignance );
  register_special_effect( 1297761, trinkets::voracious_heart_of_ulatek );
  register_special_effect( 1297760, DISABLED_EFFECT ); // Voracious Heart of Ula'tek equip driver
  register_special_effect( 1295275, trinkets::stormbound_emblem_of_dazar );
  register_special_effect( 1294744, DISABLED_EFFECT );  // Stormbound Emblem of Dazar equip driver
  register_special_effect( 1292065, trinkets::keepers_seething_core );
  register_special_effect( 1295885, trinkets::hex_lords_dooming_idol, true );
  register_special_effect( 1295884, DISABLED_EFFECT );  // Hex Lord's Dooming Idol equip driver
  register_special_effect( 1295553, trinkets::vashniks_sanguine_rancor );
  register_special_effect( 1295833, trinkets::vexhuls_everflowing_gland );
  register_special_effect( 1295832, DISABLED_EFFECT );  // Vexhul's Everflowing Gland equip driver
  register_special_effect( 1291728, bite_of_zuljan::zuljins_guillotine_technique );
  register_special_effect( 1293304, trinkets::knot_of_writhing_serpents );
  register_special_effect( 1294329, trinkets::ulateks_faithful );
  register_special_effect( 1293326, trinkets::tattered_amani_war_banner );
  register_special_effect( 1294746, trinkets::sethraliss_defiled_relic );
  register_special_effect( 1294747, DISABLED_EFFECT );  // Sethraliss' Defiled Relic equip driver
  register_special_effect( 1291894, trinkets::soulcoiler_ritual_vessel );
  register_special_effect( 1291885, DISABLED_EFFECT );  // Soulcoiler Ritual Vessel equip Driver
  register_special_effect( 1306743, trinkets::ophidian_bone_whistle );
  register_special_effect( 1296883, DISABLED_EFFECT );  // Ophidian Bone Whistle equip driver
  register_special_effect( 1295617, trinkets::sszoraks_ferocity );
  register_special_effect( 1307356, DISABLED_EFFECT );  // Sszorak's Ferocity killing blow driver
  register_special_effect( 1295643, trinkets::idol_of_the_howling_nexus );
  register_special_effect( 1293311, trinkets::coiled_fangstone );
  set_min_version( "12.1.5" );
  register_special_effect( 1310404, trinkets::twisted_horrors_tendril );
  register_special_effect( 1310446, DISABLED_EFFECT );  // twisted horror's tendril new target driver
  set_min_version( "12.2.0" );
  register_special_effect( 1319397, trinkets::experimental_azerite_infuser );
  register_special_effect( 1319731, trinkets::scyphozoan_proliferator );
  register_special_effect( 1326533, DISABLED_EFFECT ); // Enigmatic Constellation Carver's Effect Driver
  register_special_effect( 1319385, trinkets::enigmatic_constellation_carver );
  register_special_effect( 1319363, trinkets::harbingers_eclipsing_onyx );
  register_special_effect( 1319472, DISABLED_EFFECT ); // Prism of the Endless Cosmos equip driver
  register_special_effect( 1327566, trinkets::prism_of_the_endless_cosmos );
  register_special_effect( 1319405, trinkets::prototype_pocket_forge );
  register_special_effect( 1321195, DISABLED_EFFECT ); // Prototype Pocket Forge out-of-combat mode toggle
  register_special_effect( 1319390, trinkets::cosmic_communicator );
  register_special_effect( 1328445, DISABLED_EFFECT ); // Cosmic Communicator values
  register_special_effect( 1319422, trinkets::repurposed_realmguard_canister );
  register_special_effect( 1319408, trinkets::fragment_of_ephemeral_futures );
  register_special_effect( 1319932, DISABLED_EFFECT ); // Purified Heart of Madness storage driver
  register_special_effect( 1325769, trinkets::purified_heart_of_madness );
  register_special_effect( 1324896, trinkets::world_souls_fleeting_splinter );
  register_special_effect( 1324898, trinkets::mending_soul_splinter );
  register_special_effect( 1324899, trinkets::warding_soul_splinter );
  register_special_effect( 1324900, trinkets::burning_soul_splinter );
  register_special_effect( 1319398, trinkets::keepers_forgebeacon );
  register_special_effect( 1327980, DISABLED_EFFECT ); // Keeper's Forgebeacon damage values
  register_special_effect( 1312036, trinkets::foremans_shiny_bucket_equip );
  register_special_effect( 1319137, trinkets::foremans_shiny_bucket );
  register_special_effect( 1312057, DISABLED_EFFECT );  // Flickering Azerite Corestone's Effect Driver
  register_special_effect( 1312060, trinkets::flickering_azerite_corestone );
  register_special_effect( 1319600, trinkets::worldsong_emitter );
  register_special_effect( 1319654, trinkets::overloaded_titancore );
  reset_version_check();
  // Weapons
  register_special_effect( { 1253357, 1253359 }, weapons::torments_duality );  // umbral sabre & radiant foil
  register_special_effect( 1266257, weapons::lightless_lament );
  register_special_effect( 1250529, weapons::murder_row_fishhook );
  set_min_version( "12.1.0" );
  register_special_effect( 1296874, weapons::polished_lightwood_channeler );
  register_special_effect( 1298085, weapons::janthrazet_the_soul_fang );
  register_special_effect( 1296732, weapons::sharpened_lightwood_slasher );
  register_special_effect( 1298023, weapons::zathatek_breath_of_corruption );
  register_special_effect( 1291718, bite_of_zuljan::venomfang );
  set_min_version( "12.1.5" );
  register_special_effect( 1309762, weapons::lights_justice );
  set_min_version( "12.2.0" );
  register_special_effect( 1312105, weapons::extirpators_ruinous_greatspear );
  register_special_effect( 1323376, weapons::celestial_earthshaper );
  reset_version_check();
  // Armor
  register_special_effect( 1271211, armors::eternal_voidsong_chain );
  register_special_effect( 1243883, armors::necrotic_hexweave );
  register_special_effect( 1243876, armors::rangergenerals_call );
  register_special_effect( 1243903, armors::azerothian_power );
  register_special_effect( 1241529, armors::arcanoweave_cord );
  register_special_effect( 1241503, armors::sunfire_sash );
  set_min_version( "12.0.7" );
  register_special_effect( 1285138, armors::sporecallers_blooming_loop );
  register_special_effect( 1285139, armors::rotmires_sporeheart );
  set_min_version( "12.1.0" );
  register_special_effect( { 1307906, 1307923, 1307928 }, armors::venomcursed );
  register_special_effect( 1317582, armors::venomcursed_ascendance );
  set_min_version( "12.1.5" );
  register_special_effect( 1310208, armors::void_eruption );
  register_special_effect( 1310082, armors::call_the_swarm );
  reset_version_check();
  // Sets
  register_special_effect( 1281574, sets::voidlight_bindings );
  register_special_effect( 1281581, DISABLED_EFFECT );  // voidlight bindings equip effect
  register_special_effect( 1244005, sets::murder_row_materials );
  register_special_effect( 1259297, DISABLED_EFFECT );  // murder row materials equip effect
  register_special_effect( 1244021, sets::root_wardens_regalia );
  register_special_effect( 1241262, sets::arcanoweave_trappings );
  register_special_effect( 1270977, sets::sunfire_silk_trappings );
  register_special_effect( 1253358, DISABLED_EFFECT );  // torments duality
  register_special_effect( 253819, sets::umbral_shift );
  register_special_effect( 1290152, DISABLED_EFFECT ); // umbral shift equip effect
  register_special_effect( 1291726, DISABLED_EFFECT ); // bite of zuljan set bonus, handled by bite_of_zuljan::zuljins_guillotine_technique
  // Omnium Folio
  set_min_version( "12.0.7" );
  register_special_effect( 1279599, omnium::rune_of_unleashed_fire );
  register_special_effect( 1279596, omnium::rune_of_voidtouched_orbs );
  register_special_effect( 1287555, DISABLED_EFFECT );  // rune of lingering
  register_special_effect( 1279609, DISABLED_EFFECT );  // rune of critical power
  register_special_effect( 1279610, DISABLED_EFFECT );  // rune of burning haste
  register_special_effect( 1279612, DISABLED_EFFECT );  // rune of masterful cunning
  register_special_effect( 1279613, DISABLED_EFFECT );  // rune of the versatile warrior
  register_special_effect( 1279614, DISABLED_EFFECT );  // rune of overload
  register_special_effect( 1279615, DISABLED_EFFECT );  // rune of residual energy
  register_special_effect( 1279616, DISABLED_EFFECT );  // rune of echoes
  set_min_version( "12.1.7" );
  register_special_effect( 1324888, DISABLED_EFFECT );  // Rune of Empowerment
  register_special_effect( 1324904, omnium::rune_of_critical_mass );
  reset_version_check();
  // Fabled
  set_min_version( "12.2.0" );
  register_special_effect( 1328804, fabled::reaping );
  register_special_effect( 1328805, fabled::critical_overpower );
  register_special_effect( 1328806, fabled::chronosurge );
  register_special_effect( 1328946, fabled::readiness );
  reset_version_check();

}

void register_target_data_initializers( sim_t& )
{}

void register_actor_initializers( sim_t& sim )
{
  // Assume Canister's reduction precedes Bucket's redirect and Keeper's shield.
  // Keep the original position before class absorbs without depending on slot order.
  sim.register_actor_initializer( "absorb_priority", -1, []( player_t* p ) {
    for ( auto id : { 1319422u, 1319137u, 1319398u } )
      if ( p->instant_absorb_list.count( id ) )
        p->absorb_priority.push_back( id );
  } );
}

void register_hotfixes()
{}

action_t* create_action( player_t* /*p*/ , std::string_view /*name*/, std::string_view /*opt*/ )
{
  return nullptr;
}

double bandolier_mul( player_t* p )
{
  if ( unique_gear::find_special_effect( p, 1251905 ) )
    return 2.0;  // hardcoded
  else
    return 1.0;
}
}  // namespace unique_gear::midnight
