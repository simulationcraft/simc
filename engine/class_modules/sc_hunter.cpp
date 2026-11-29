// ==========================================================================
// Dedmonwakeen's DPS-DPM Simulator.
// Send questions to natehieter@gmail.com
// ==========================================================================
//
// Forever Hunter — initial combat module (ranged core).
// Scope v1: Auto Shot, Aspect of the Hawk, Serpent Sting, Arcane Shot,
// Aimed Shot, Multi-Shot, Rapid Fire. No pet / Lone Wolf / melee SV yet.
// Pattern mirrors Forever warrior/warlock modules for an upstream PR.
//

#include "simulationcraft.hpp"
#include "action/parse_effects.hpp"
#include "class_modules/apl/hunter.hpp"

namespace
{
// ==========================================================================
// Hunter
// ==========================================================================

struct spell_rank_t
{
  unsigned spell_id;
};

template <typename RANKS>
auto max_rank( const player_t* player, const RANKS& ranks )
{
  typename RANKS::value_type best {};
  unsigned best_level = 0;

  for ( const auto& rank : ranks )
  {
    const spell_data_t* spell = player->find_spell( rank.spell_id );

    if ( spell->ok() && spell->level() >= best_level )
    {
      best       = rank;
      best_level = spell->level();
    }
  }

  return best;
}

constexpr std::array serpent_sting_ranks {
  // Classic ranks
  spell_rank_t{ 1978 },
  spell_rank_t{ 13549 },
  spell_rank_t{ 13550 },
  spell_rank_t{ 13551 },
  spell_rank_t{ 13552 },
  spell_rank_t{ 13553 },
  spell_rank_t{ 13554 },
  spell_rank_t{ 13555 },
  spell_rank_t{ 25295 },
  // Forever remakes (Always Hit / No Active Defense) — preferred at equal level
  spell_rank_t{ 425728 },
  spell_rank_t{ 425729 },
  spell_rank_t{ 425730 },
  spell_rank_t{ 425732 },
  spell_rank_t{ 425733 },
  spell_rank_t{ 425734 },
  spell_rank_t{ 425735 },
  spell_rank_t{ 425736 },
  spell_rank_t{ 425737 },
};

constexpr std::array arcane_shot_ranks {
  spell_rank_t{ 3044 },
  spell_rank_t{ 14281 },
  spell_rank_t{ 14282 },
  spell_rank_t{ 14283 },
  spell_rank_t{ 14284 },
  spell_rank_t{ 14285 },
  spell_rank_t{ 14286 },
  spell_rank_t{ 14287 },
};

constexpr std::array aimed_shot_ranks {
  spell_rank_t{ 19434 },
  spell_rank_t{ 20900 },
  spell_rank_t{ 20901 },
  spell_rank_t{ 20902 },
  spell_rank_t{ 20903 },
  spell_rank_t{ 20904 },
};

constexpr std::array aspect_hawk_ranks {
  spell_rank_t{ 13165 },
  spell_rank_t{ 14318 },
  spell_rank_t{ 14319 },
  spell_rank_t{ 14320 },
  spell_rank_t{ 14321 },
  spell_rank_t{ 14322 },
  spell_rank_t{ 25296 },
};

struct hunter_t : public player_t
{
  hunter_t( sim_t* sim, util::string_view name, race_e r = RACE_NONE ) :
    player_t( sim, HUNTER, name, r )
  {}

  resource_e primary_resource() const override { return RESOURCE_MANA; }

  void init_base_stats() override;
  void create_buffs() override;
  void init_spells() override;

  action_t* create_action( util::string_view name, util::string_view options_str ) override;
  void init_action_list() override;

  std::string default_potion() const override { return hunter_apl::potion( this ); }
  std::string default_flask() const override  { return hunter_apl::flask( this ); }
  std::string default_food() const override   { return hunter_apl::food( this ); }

  struct buffs_t
  {
    stat_buff_t* aspect_of_the_hawk = nullptr;
    buff_t*      rapid_fire         = nullptr;
  } buff;
};

template <class Base>
struct hunter_action_t : public parse_action_effects_t<Base>
{
private:
  using ab = parse_action_effects_t<Base>;

public:
  using base_t = hunter_action_t<Base>;

  template <typename... Args>
  hunter_action_t( Args&&... args ) : ab( std::forward<Args>( args )... )
  {}

  hunter_t* p()
  { return debug_cast<hunter_t*>( this->player ); }

  const hunter_t* p() const
  { return debug_cast<const hunter_t*>( this->player ); }
};

using hunter_spell_t = hunter_action_t<spell_t>;

static bool is_forever_ranged_weapon( weapon_e type )
{
  return type == WEAPON_BOW || type == WEAPON_GUN || type == WEAPON_CROSSBOW;
}

// Prefer dedicated ranged slot; fall back to main_hand if the bow was parked there.
static weapon_t* hunter_ranged_weapon( hunter_t* p )
{
  weapon_t& ranged = p->equipped_weapons[ SLOT_RANGED ];
  if ( is_forever_ranged_weapon( ranged.type ) )
    return &ranged;

  weapon_t& mh = p->equipped_weapons[ SLOT_MAIN_HAND ];
  if ( is_forever_ranged_weapon( mh.type ) )
    return &mh;

  return nullptr;
}

// Ranged attacks bind the bow/gun even when melee occupies main_hand.
struct hunter_ranged_t : public hunter_action_t<ranged_attack_t>
{
  template <typename... Args>
  hunter_ranged_t( Args&&... args ) : hunter_action_t( std::forward<Args>( args )... )
  {
    if ( auto* rw = hunter_ranged_weapon( p() ) )
    {
      if ( !weapon || !is_forever_ranged_weapon( weapon->type ) )
        weapon = rw;
    }
  }
};

// --------------------------------------------------------------------------
// Auto Shot
// --------------------------------------------------------------------------

struct hunter_auto_shot_t : public hunter_ranged_t
{
  hunter_auto_shot_t( hunter_t* player, weapon_t* w )
    : hunter_ranged_t( "auto_shot", player, player->find_spell( 75 ) )
  {
    background        = true;
    repeating         = true;
    special           = false;
    may_crit          = true;
    may_glance        = false;
    trigger_gcd       = 0_ms;
    weapon            = w;
    weapon_multiplier = 1.0;
    base_execute_time = w->swing_time;
    school            = SCHOOL_PHYSICAL;
  }
};

// Classic/Forever hunters: melee in main_hand/off_hand, Auto Shot from ranged=.
struct hunter_start_attack_t : public action_t
{
  hunter_start_attack_t( hunter_t* p, util::string_view options_str )
    : action_t( ACTION_OTHER, "auto_attack", p )
  {
    parse_options( options_str );
    trigger_gcd           = 0_ms;
    ignore_false_positive = true;

    weapon_t* rw = hunter_ranged_weapon( p );
    if ( !rw )
    {
      sim->error( "{}: Forever Hunter requires a bow/gun/crossbow in ranged= (or main_hand=).", *p );
      background = true;
      return;
    }

    // Auto Shot is scheduled on main_hand_attack (same hook warriors use for melee).
    p->main_hand_attack = new hunter_auto_shot_t( p, rw );
  }

  void execute() override
  {
    player->main_hand_attack->schedule_execute();
  }

  bool ready() override
  {
    if ( !player->main_hand_attack )
      return false;
    if ( player->is_moving() )
      return false;
    return player->main_hand_attack->execute_event == nullptr;
  }
};

// --------------------------------------------------------------------------
// Buffs / utility
// --------------------------------------------------------------------------

struct aspect_of_the_hawk_t : public hunter_spell_t
{
  aspect_of_the_hawk_t( hunter_t* player, util::string_view options_str )
    : hunter_spell_t( "aspect_of_the_hawk", player,
                      player->find_spell( max_rank( player, aspect_hawk_ranks ).spell_id ) )
  {
    parse_options( options_str );
    harmful  = false;
    may_miss = false;
    target   = player;
  }

  void execute() override
  {
    hunter_spell_t::execute();
    p()->buff.aspect_of_the_hawk->trigger();
  }
};

struct rapid_fire_t : public hunter_spell_t
{
  rapid_fire_t( hunter_t* player, util::string_view options_str )
    : hunter_spell_t( "rapid_fire", player, player->find_spell( 3045 ) )
  {
    parse_options( options_str );
    harmful  = false;
    may_miss = false;
    target   = player;
  }

  void execute() override
  {
    hunter_spell_t::execute();
    p()->buff.rapid_fire->trigger();
  }
};

// --------------------------------------------------------------------------
// Damaging shots
// --------------------------------------------------------------------------

struct serpent_sting_t : public hunter_ranged_t
{
  serpent_sting_t( hunter_t* player, util::string_view options_str )
    : hunter_ranged_t( "serpent_sting", player,
                       player->find_spell( max_rank( player, serpent_sting_ranks ).spell_id ) )
  {
    parse_options( options_str );
    dot_behavior = DOT_CLIP;
    // Forever remakes are Always Hit; classic ranks still use the ranged table.
    if ( data().flags( spell_attribute::SX_ALWAYS_HIT ) )
    {
      may_miss = may_dodge = may_parry = may_block = false;
    }
  }
};

struct arcane_shot_t : public hunter_ranged_t
{
  arcane_shot_t( hunter_t* player, util::string_view options_str )
    : hunter_ranged_t( "arcane_shot", player,
                       player->find_spell( max_rank( player, arcane_shot_ranks ).spell_id ) )
  {
    parse_options( options_str );
  }
};

struct aimed_shot_t : public hunter_ranged_t
{
  aimed_shot_t( hunter_t* player, util::string_view options_str )
    : hunter_ranged_t( "aimed_shot", player,
                       player->find_spell( max_rank( player, aimed_shot_ranks ).spell_id ) )
  {
    parse_options( options_str );
  }
};

struct multi_shot_t : public hunter_ranged_t
{
  multi_shot_t( hunter_t* player, util::string_view options_str )
    : hunter_ranged_t( "multi_shot", player, player->find_spell( 2643 ) )
  {
    parse_options( options_str );
    aoe = as<int>( data().effectN( 1 ).chain_target() );
    if ( aoe < 1 )
      aoe = 3;
  }
};

// --------------------------------------------------------------------------
// Player overrides
// --------------------------------------------------------------------------

void hunter_t::init_base_stats()
{
  // Classic/Forever hunter: Agility feeds attack power; Strength also feeds melee AP.
  base.attack_power_per_agility  = 1.0;
  base.attack_power_per_strength = 1.0;
  base.distance                  = 30.0;

  player_t::init_base_stats();

  base.attack_crit_chance = get_passive_player_value( 0.0, "attack_crit" );
  base.spell_crit_chance  = get_passive_player_value( 0.0, "spell_crit" );
}

void hunter_t::create_buffs()
{
  // Aspect of the Hawk: A_MOD_RANGED_ATTACK_POWER → STAT_ATTACK_POWER via stat_buff_t
  buff.aspect_of_the_hawk = make_buff<stat_buff_t>( this, "aspect_of_the_hawk",
      find_spell( max_rank( this, aspect_hawk_ranks ).spell_id ) );

  // Rapid Fire: +40% ranged/melee attack speed (Forever maps ranged haste → haste pct buff)
  buff.rapid_fire = make_buff( this, "rapid_fire", find_spell( 3045 ) )
                        ->set_default_value_from_effect( 1 )
                        ->set_pct_buff_type( STAT_PCT_BUFF_HASTE )
                        ->add_invalidate( CACHE_AUTO_ATTACK_SPEED );

  player_t::create_buffs();
}

void hunter_t::init_spells()
{
  player_t::init_spells();

  parse_all_class_passives();
  parse_all_passive_talents();
}

action_t* hunter_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "auto_attack" )       return new hunter_start_attack_t( this, options_str );
  if ( name == "aspect_of_the_hawk" ) return new aspect_of_the_hawk_t( this, options_str );
  if ( name == "rapid_fire" )        return new rapid_fire_t( this, options_str );
  if ( name == "serpent_sting" )     return new serpent_sting_t( this, options_str );
  if ( name == "arcane_shot" )       return new arcane_shot_t( this, options_str );
  if ( name == "aimed_shot" )        return new aimed_shot_t( this, options_str );
  if ( name == "multi_shot" )        return new multi_shot_t( this, options_str );

  return player_t::create_action( name, options_str );
}

void hunter_t::init_action_list()
{
  if ( !action_list_str.empty() )
  {
    player_t::init_action_list();
    return;
  }

  clear_action_priority_lists();
  hunter_apl::hunter( this );
  use_default_action_list = true;
  player_t::init_action_list();
}

struct hunter_module_t : public module_t
{
  hunter_module_t() : module_t( HUNTER ) {}

  player_t* create_player( sim_t* sim, util::string_view name, race_e r = RACE_NONE ) const override
  {
    return new hunter_t( sim, name, r );
  }

  bool valid() const override { return true; }

  void register_hotfixes() const override {}

  void register_actor_initializers( sim_t* ) const override {}
};
}  // UNNAMED NAMESPACE

const module_t* module_t::hunter()
{
  static hunter_module_t m;
  return &m;
}
