#include "simulationcraft.hpp"

#include "sc_warlock_pets.hpp"

#include "sc_warlock.hpp"

namespace warlock
{
warlock_pet_t::warlock_pet_t( warlock_t* owner, util::string_view pet_name, pet_e pt, bool guardian )
  : pet_t( owner->sim, owner, pet_name, pt, guardian ),
    pet_affected_by(),
    pet_triggers(),
    special_action( nullptr ),
    melee_attack( nullptr ),
    summon_stats( nullptr ),
    buffs()
{
  owner_coeff.ap_from_sp = 0.5;
  owner_coeff.sp_from_sp = 1.0;
  owner_coeff.health = 0.5;

  pet_affected_by.demonic_brutality = owner->talents.demonic_brutality.ok();
  pet_affected_by.improved_demonic_tactics_delayed = false;
  pet_triggers.hellbent_commander_heartbeat = owner->talents.hellbent_commander.ok();
  pet_triggers.hellbent_commander_arise = owner->talents.hellbent_commander.ok();
  pet_triggers.hellbent_commander_demise = owner->talents.hellbent_commander.ok();
  pet_triggers.sacrificed_souls = owner->talents.sacrificed_souls.ok();

  register_on_arise_callback( this, [ owner ]() { owner->n_active_pets++; } );
  register_on_demise_callback( this, [ owner ]( const player_t* ) { owner->n_active_pets--; } );
}

warlock_t* warlock_pet_t::o()
{ return static_cast<warlock_t*>( owner ); }

const warlock_t* warlock_pet_t::o() const
{ return static_cast<warlock_t*>( owner ); }

// Whether the pet spawn that executed the action is still active
bool warlock_pet_t::is_source_spawn_alive( const action_state_t* s ) const
{
  return is_spawn_alive( debug_cast<const warlock_pet_action_state_t*>( s )->source_spawn_index );
}

void warlock_pet_t::create_buffs()
{
  pet_t::create_buffs();

  // Affliction
  if ( sim->dbc->wowv() >= wowv_t( 12, 2, 0 ) )
  {
    buffs.summoning_sickness = make_buff( this, "summoning_sickness", o()->tier.summoning_sickness_buff )
                                   ->set_default_value_from_effect( 1 );
  }

  // Demonology
  buffs.imp_gang_boss = make_buff( actor_pair_t( this, o() ), "imp_gang_boss", o()->talents.imp_gang_boss_buff )
                            ->set_default_value_from_effect( 2 );

  buffs.infernal_command = make_buff( actor_pair_t( this, o() ), "infernal_command", o()->warlock_base.infernal_command_buff )
                               ->set_default_value( o()->warlock_base.infernal_command_buff->effectN( 1 ).percent() );

  buffs.unstable_soul = make_buff( actor_pair_t( this, o() ), "unstable_soul", o()->talents.unstable_soul_buff )
                            ->set_default_value_from_effect( 1 );

  buffs.flametouched = make_buff( this, "ferocity_of_fharg", o()->talents.flametouched_buff );

  buffs.demonic_power = make_buff( this, "demonic_power", o()->talents.demonic_power_buff )
                            ->set_default_value_from_effect( 1 );

  buffs.grimoire_of_service = make_buff( this, "grimoire_of_service", o()->talents.grimoire_of_service_buff )
                                  ->set_default_value_from_effect( 1 );

  // Destruction
  buffs.embers = make_buff( this, "embers", o()->talents.embers )
                     ->set_tick_behavior( buff_tick_behavior::REFRESH )
                     ->set_tick_callback( [ this ]( buff_t*, int, timespan_t ) {
                       o()->resource_gain( RESOURCE_SOUL_SHARD, o()->talents.burning_ember->effectN( 1 ).resource(), o()->gains.infernal );
                     } );

  // All Specs


  // To avoid clogging the buff reports, we silence the pet movement statistics since Implosion uses them regularly
  // and there are a LOT of Wild Imps. We can instead lump them into a single tracking buff on the owner.
  player_t::buffs.movement->quiet = true;
  assert( player_t::buffs.movement->stack_change_callback.empty() );
  player_t::buffs.movement->set_stack_change_callback( [ this ]( buff_t*, int prev, int cur )
                            {
                              if ( cur > prev )
                                o()->buffs.pet_movement->trigger();
                              else if ( cur < prev )
                                o()->buffs.pet_movement->decrement();
                            } )
                          ->set_proc_callbacks( false );

  // These buffs are needed for operational purposes but serve little to no reporting purpose
  buffs.imp_gang_boss->quiet = true;
  buffs.infernal_command->quiet = true;
  buffs.unstable_soul->quiet = true;
  buffs.flametouched->quiet = true;
  buffs.grimoire_of_service->quiet = true;
  buffs.embers->quiet = true;
}

void warlock_pet_t::init_base_stats()
{
  pet_t::init_base_stats();

  resources.base[ RESOURCE_ENERGY ] = 200;
  resources.base_regen_per_second[ RESOURCE_ENERGY ] = 10;
  // Pet energy regeneration scales with haste
  resources.hasted[ RESOURCE_ENERGY ] = true;

  base.spell_power_per_intellect = 1.0;

  intellect_per_owner = 0;
  stamina_per_owner   = 0;

  main_hand_weapon.type = WEAPON_BEAST;
  main_hand_weapon.swing_time = 2_s;
}

void warlock_pet_t::init_action_list()
{
  if ( special_action )
  {
    if ( type == PLAYER_PET )
      special_action->background = true;
    else
      special_action->action_list = get_action_priority_list( "default" );
  }

  pet_t::init_action_list();

  if ( summon_stats )
    for ( size_t i = 0; i < action_list.size(); ++i )
      summon_stats->add_child( action_list[ i ]->stats );
}

void warlock_pet_t::schedule_ready( timespan_t delta_time, bool waiting )
{
  dot_t* d;
  if ( melee_attack && !melee_attack->execute_event &&
       ( melee_on_summon || !debug_cast<pets::warlock_pet_melee_t*>( melee_attack )->first ) &&
       !( special_action && ( d = special_action->get_dot() ) && d->is_ticking() ) )
  {
    melee_attack->schedule_execute();
  }

  pet_t::schedule_ready( delta_time, waiting );
}

// Stuff that are updated at the heartbeat update interval
void warlock_pet_t::heartbeat_update_event()
{
};

/*
Felguard had a Haste scaling energy bug that was supposedly fixed once already. Real fix apparently went live
2019-03-12. Preserving code from resource regen override for now in case of future issues. if ( !o()->dbc.ptr && ( pet_type == PET_FELGUARD ||
pet_type == PET_SERVICE_FELGUARD ) ) reg /= cache.spell_haste();
*/

double warlock_pet_t::composite_melee_haste() const
{
  double m = pet_t::composite_melee_haste();

  if ( buffs.flametouched->check() )
    m *= 1.0 + buffs.flametouched->data().effectN( 1 ).percent();

  return m;
}

double warlock_pet_t::composite_melee_auto_attack_speed() const
{
  double m = pet_t::composite_melee_auto_attack_speed();

  if ( buffs.flametouched->check() )
    m /= 1.0 + buffs.flametouched->data().effectN( 1 ).percent();

  return m;
}

double warlock_pet_t::composite_melee_crit_chance() const
{
  double m = pet_t::composite_melee_crit_chance();

  if ( is_main_pet || pet_affected_by.improved_demonic_tactics_delayed )
    m *= 1.0 + o()->talents.improved_demonic_tactics->effectN( 1 ).percent();

  return m;
}

double warlock_pet_t::composite_spell_crit_chance() const
{
  double m = pet_t::composite_spell_crit_chance();

  if ( is_main_pet || pet_affected_by.improved_demonic_tactics_delayed )
    m *= 1.0 + o()->talents.improved_demonic_tactics->effectN( 1 ).percent();

  return m;
}

double warlock_pet_t::composite_player_critical_damage_multiplier( const action_state_t* s, school_e school ) const
{
  double m = pet_t::composite_player_critical_damage_multiplier( s, school );

  // NOTE: 2026-12-12 Demonic Brutality's demon crit bonus (#2) is lost if the pet despawned before the damage is calculated (bug)
  if ( pet_affected_by.demonic_brutality && ( !o()->bugs || is_source_spawn_alive( s ) ) )
  {
    // Currently bugged and giving 260% crit damage instead of 230%. Preserving the
    // option to use the intended value for now in case of future issues.
    if ( !o()->bugs )
      m += o()->talents.demonic_brutality->effectN( 2 ).percent() * 0.5;
    else
      m += o()->talents.demonic_brutality->effectN( 2 ).percent();
  }

  return m;
}

double warlock_pet_t::spawn_distance( const player_t* t ) const
{
  // Distance from the summon position of the pet to t, assuming that the owner is facing t
  return std::hypot( o()->get_player_distance( *t ) - spawn_offset, spawn_offset );
}

double warlock_pet_t::random_spawn_distance( const player_t* t, double radius ) const
{
  // Distance to t from a random position around the owner, in a ring between 3 yards and the summon radius
  const double r = std::sqrt( rng().range( std::min( 9.0, radius * radius ), radius * radius ) );
  const double angle = rng().range( 2.0 * m_pi );
  return std::hypot( o()->get_player_distance( *t ) - r * std::cos( angle ), r * std::sin( angle ) );
}

void warlock_pet_t::set_diagonal_spawn( double radius )
{
  // Pets summoned diagonally (45 degrees) to the owner, in front (positive radius) or behind (negative radius)
  spawn_offset = radius * std::sqrt( 0.5 );
}

void warlock_pet_t::arise()
{
  if ( spawn_offset != 0.0 )
    current.distance = spawn_distance( target );

  if ( melee_attack && melee_on_summon )
    melee_attack->reset();

  pet_t::arise();

  if ( pet_triggers.hellbent_commander_arise )
  {
    o()->buffs.hellbent_commander->trigger();
    assert( ( bugs || o()->buffs.hellbent_commander->check() == o()->active_demon_count() ) && "Incorrect Demon Count for Hellbent Commander" );
  }
}

void warlock_pet_t::demise()
{
  if ( !current.sleeping )
  {
    // Prevent reused pets from inheriting the pending GCD
    gcd_ready = sim->current_time();

    if ( pet_triggers.hellbent_commander_demise )
    {
      o()->buffs.hellbent_commander->decrement();
    }

    pet_affected_by.improved_demonic_tactics_delayed = false;
  }

  pet_t::demise();

  if ( melee_attack )
    melee_attack->reset();

  assert( ( bugs || !o()->talents.hellbent_commander.ok() || o()->buffs.hellbent_commander->check() == o()->active_demon_count() ) && "Incorrect Demon Count for Hellbent Commander" );
}

 // TODO: Add all pet spells to base warlock data

warlock_pet_td_t::warlock_pet_td_t( player_t* target, warlock_pet_t& p ) :
  actor_target_data_t( target, &p ), pet( p )
{
  debuffs.whiplash = make_buff( *this, "whiplash", pet.o()->find_spell( 6360 ) )
                        ->set_default_value( pet.o()->find_spell( 6360 )->effectN( 2 ).percent() )
                        ->set_max_stack( pet.o()->find_spell( 6360 )->max_stacks() - 1 ); // Data erroneously has 11 as the maximum stack
}

namespace pets
{
warlock_simple_pet_t::warlock_simple_pet_t( warlock_t* owner, util::string_view pet_name, pet_e pt )
  : warlock_pet_t( owner, pet_name, pt, true ), special_ability( nullptr )
{ resource_regeneration = regen_type::DISABLED; }

timespan_t warlock_simple_pet_t::available() const
{
  if ( !special_ability || !special_ability->cooldown )
    return warlock_pet_t::available();

  timespan_t cd_remains = special_ability->cooldown->ready - sim->current_time();

  if ( cd_remains <= 1_ms )
    return warlock_pet_t::available();

  return cd_remains;
}

warlock_pet_spell_t::warlock_pet_spell_t( util::string_view token, warlock_pet_t* p, const spell_data_t* s )
  : base_t( token, p, s )
{
  affected_by.xalans_cruelty_effect_6 = p->o()->hero.xalans_cruelty.ok() && data().affected_by_label( p->o()->hero.xalans_cruelty->effectN( 6 ) );
  affected_by.xalans_cruelty_effect_9 = p->o()->hero.xalans_cruelty.ok() && data().affected_by_label( p->o()->hero.xalans_cruelty->effectN( 9 ) );

  affected_by.xalans_ferocity_effect_6 = p->o()->hero.xalans_ferocity.ok() && data().affected_by_label( p->o()->hero.xalans_ferocity->effectN( 6 ) );
  affected_by.xalans_ferocity_effect_7 = p->o()->hero.xalans_ferocity.ok() && data().affected_by_label( p->o()->hero.xalans_ferocity->effectN( 7 ) );
}

warlock_pet_spell_t::warlock_pet_spell_t( warlock_pet_t* p, util::string_view n )
  : warlock_pet_spell_t( n, p, p->find_pet_spell( n ) )
{ }

double warlock_pet_spell_t::composite_crit_chance_multiplier() const
{
  double m = base_t::composite_crit_chance_multiplier();

  // Xalan's Cruelty effect #6 (id=1190450) is 'Apply Aura Pet (174)' and requires manual handling
  if ( affected_by.xalans_cruelty_effect_6 )
    m *= 1.0 + p()->o()->hero.xalans_cruelty->effectN( 6 ).percent();

  // Xalan's Cruelty effect #9 (id=1322330) is 'Apply Aura Pet (174)' and requires manual handling
  if ( affected_by.xalans_cruelty_effect_9 )
    m *= 1.0 + p()->o()->hero.xalans_cruelty->effectN( 9 ).percent();

  // Xalan's Ferocity effect #6 (id=1166684) is 'Apply Aura Pet (174)' and requires manual handling
  if ( affected_by.xalans_ferocity_effect_6 )
    m *= 1.0 + p()->o()->hero.xalans_ferocity->effectN( 6 ).percent();

  // Xalan's Ferocity effect #7 (id=1190448) is 'Apply Aura Pet (174)' and requires manual handling
  if ( affected_by.xalans_ferocity_effect_7 )
    m *= 1.0 + p()->o()->hero.xalans_ferocity->effectN( 7 ).percent();

  return m;
}

namespace base
{

/// Felhunter Begin

felhunter_pet_t::felhunter_pet_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_FELHUNTER, false )
{
  npc_id = owner->find_spell( 691 )->effectN( 1 ).misc_value1();

  // NOTE: 2026-07-11 Main pets do not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;

  action_list_str = "travel/shadow_bite";

  is_main_pet = true;
}

struct spell_lock_t : public warlock_pet_spell_t
{
  spell_lock_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_spell_t( "Spell Lock", p, p->find_spell( 19647 ) )
  {
    parse_options( options_str );

    may_miss = may_block = may_dodge = may_parry = false;
    ignore_false_positive = is_interrupt = true;
  }
};

void felhunter_pet_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 2.565;
  owner_coeff.sp_from_sp = 5.175;

  melee_attack = new warlock_pet_melee_t( this );
  special_action = new spell_lock_t( this, "" );
}

action_t* felhunter_pet_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "shadow_bite" )
    return new warlock_pet_melee_attack_t( this, "Shadow Bite" );
  if ( name == "spell_lock" )
    return new spell_lock_t( this, options_str );

  return warlock_pet_t::create_action( name, options_str );
}

/// Felhunter End

/// Imp Begin

imp_pet_t::imp_pet_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_IMP, false ), firebolt_cost( find_spell( 3110 )->cost( POWER_ENERGY ) )
{
  npc_id = owner->find_spell( 688 )->effectN( 1 ).misc_value1();

  // NOTE: 2026-07-11 Main pets do not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;

  action_list_str = "firebolt";

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 2.8125;
  owner_coeff.sp_from_sp = 5.625;
  owner_coeff.health = 0.45;

  is_main_pet = true;
}

action_t* imp_pet_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "firebolt" )
    return new warlock_pet_spell_t( "Firebolt", this, this->find_spell( 3110 ) );

  return warlock_pet_t::create_action( name, options_str );
}

timespan_t imp_pet_t::available() const
{
  double deficit = resources.current[ RESOURCE_ENERGY ] - firebolt_cost;

  if ( deficit >= 0 )
    return warlock_pet_t::available();

  double time_to_threshold = std::fabs( deficit ) / resource_regen_per_second( RESOURCE_ENERGY );

  // Fuzz regen by making the pet wait a bit extra if it's just below the resource threshold
  if ( time_to_threshold < 0.001 )
    return warlock_pet_t::available();

  return timespan_t::from_seconds( time_to_threshold );
}

/// Imp End

/// Sayaad Begin

sayaad_pet_t::sayaad_pet_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_SAYAAD, false )
{
  npc_id = owner->find_spell( 366222 )->effectN( 1 ).misc_value1();

  // NOTE: 2026-07-11 Main pets do not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;

  action_list_str = "travel/whiplash/lash_of_pain";

  is_main_pet = true;
}

void sayaad_pet_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 2.565;
  owner_coeff.sp_from_sp = 5.175;

  main_hand_weapon.swing_time = 3_s;

  melee_attack = new warlock_pet_melee_t( this );
}

struct whiplash_t : public warlock_pet_spell_t
{
  whiplash_t( warlock_pet_t* p ) : warlock_pet_spell_t( p, "Whiplash" )
  { }

  void impact( action_state_t* s ) override
  {
    warlock_pet_spell_t::impact( s );

    pet_td( s->target )->debuffs.whiplash->trigger();
  }
};

double sayaad_pet_t::composite_player_target_multiplier( player_t* target, school_e school ) const
{
  double m = warlock_pet_t::composite_player_target_multiplier( target, school );

  m *= 1.0 + get_target_data( target )->debuffs.whiplash->check_stack_value();

  return m;
}

action_t* sayaad_pet_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "lash_of_pain" )
    return new warlock_pet_spell_t( this, "Lash of Pain" );
  if ( name == "whiplash" )
    return new whiplash_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

/// Sayaad End

/// Voidwalker Begin

voidwalker_pet_t::voidwalker_pet_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_VOIDWALKER, false )
{
  npc_id = owner->find_spell( 697 )->effectN( 1 ).misc_value1();

  // NOTE: 2026-07-11 Main pets do not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;

  action_list_str = "travel/consuming_shadows";

  is_main_pet = true;
}

struct consuming_shadows_t : public warlock_pet_spell_t
{
  consuming_shadows_t( warlock_pet_t* p )
    : warlock_pet_spell_t( p, "Consuming Shadows" )
  {
    aoe = -1;
    may_crit = false;
  }
};

void voidwalker_pet_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 2.565;
  owner_coeff.sp_from_sp = 5.175;
  owner_coeff.health = 0.7;

  melee_attack = new warlock_pet_melee_t( this );
}

action_t* voidwalker_pet_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "consuming_shadows" )
    return new consuming_shadows_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

/// Voidwalker End

}  // namespace base

namespace demonology
{

/// Felguard Begin

felguard_pet_t::felguard_pet_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_FELGUARD, false ),
    min_energy_threshold( find_spell( 89751 )->cost( POWER_ENERGY ) ),
    max_energy_threshold( 100 )
{
  npc_id = owner->talents.summon_felguard->effectN( 1 ).misc_value1();

  // NOTE: 2026-07-11 Main pets do not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;

  action_list_str = "travel";

  if ( !owner->disable_auto_felstorm )
    action_list_str += "/felstorm";
  action_list_str += "/legion_strike,if=energy>=" + util::to_string( max_energy_threshold );

  felstorm_cd = get_cooldown( "felstorm" );

  is_main_pet = true;
}

struct felguard_melee_t : public warlock_pet_melee_t
{
  felguard_melee_t( warlock_pet_t* p, double wm, const char* name = "melee" ) :
    warlock_pet_melee_t ( p, wm, name )
  { }
};

struct axe_toss_t : public warlock_pet_spell_t
{
  axe_toss_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_spell_t( "Axe Toss", p, p->find_spell( 89766 ) )
  {
    parse_options( options_str );

    may_miss = may_block = may_dodge = may_parry = false;
    ignore_false_positive = is_interrupt = true;
    usable_while_casting = true;
  }
};

struct legion_strike_t : public warlock_pet_melee_attack_t
{
  legion_strike_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_melee_attack_t( p, "Legion Strike" )
  {
    parse_options( options_str );
    aoe = -1;
    weapon = &( p->main_hand_weapon );
  }
};

struct felstorm_t : public warlock_pet_melee_attack_t
{
  struct felstorm_tick_t : public warlock_pet_melee_attack_t
  {
    felstorm_tick_t( warlock_pet_t* p, const spell_data_t *s )
      : warlock_pet_melee_attack_t( "Felstorm (tick)", p, s )
    {
      aoe = -1;
      reduced_aoe_targets = data().effectN( 3 ).base_value();
      background = true;
      weapon = &( p->main_hand_weapon );
    }
  };

  felstorm_t( warlock_pet_t* p, util::string_view options_str, const std::string n = "Felstorm" )
    : warlock_pet_melee_attack_t( n, p, p->find_spell( 89751 ) )
  {
    parse_options( options_str );
    tick_zero = true;
    hasted_ticks = true;
    may_miss = false;
    may_crit = false;
    channeled = true;

    tick_action = new felstorm_tick_t( p, p->find_spell( 89753 ) );
  }

  // NOTE: Although Felstorm is a "melee" attack, its duration/ticks depend on the pet's 'spell_cast_speed'
  double composite_haste() const override
  { return action_t::composite_haste() * player->cache.spell_cast_speed(); }

  timespan_t composite_dot_duration( const action_state_t* s ) const override
  { return s->action->tick_time( s ) * data().duration().total_seconds(); }

  void execute() override
  {
    warlock_pet_melee_attack_t::execute();

    p()->melee_attack->cancel();
  }
};

timespan_t felguard_pet_t::available() const
{
  double energy_threshold = max_energy_threshold;
  double time_to_felstorm = ( felstorm_cd->ready - sim->current_time() ).total_seconds();
  double time_to_threshold = 0;
  double time_to_next_event = 0;

  if ( time_to_felstorm <= 0 )
    energy_threshold = min_energy_threshold;

  double deficit = resources.current[ RESOURCE_ENERGY ] - energy_threshold;

  // Not enough energy, figure out how many milliseconds it'll take to get
  if ( deficit < 0 )
    time_to_threshold = util::ceil( std::fabs( deficit ) / resource_regen_per_second( RESOURCE_ENERGY ), 3 );

  // Fuzz regen by making the pet wait a bit extra if it's just below the resource threshold
  if ( time_to_threshold < 0.001 )
    return warlock_pet_t::available();

  // Next event is either going to be the time to felstorm, or the time to gain enough energy for a
  // threshold value

  if ( time_to_felstorm <= 0 )
    time_to_next_event = time_to_threshold;
  else
    time_to_next_event = std::min( time_to_felstorm, time_to_threshold );

  if ( sim->debug )
  {
    sim->out_debug.print( "{} waiting, deficit={}, threshold={}, t_threshold={}, t_felstorm={} t_wait={}", name(),
                          deficit, energy_threshold, time_to_threshold, time_to_felstorm, time_to_next_event );
  }

  if ( time_to_next_event < 0.001 )
    return warlock_pet_t::available();
  else
    return timespan_t::from_seconds( time_to_next_event );
}

void felguard_pet_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  // Felguard is the only warlock pet type to use an actual weapon.
  main_hand_weapon.type = WEAPON_AXE_2H;
  melee_attack = new felguard_melee_t( this, 1.0, "melee" );

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 1.82412;
  owner_coeff.sp_from_sp = 1.74228; // not validated
  owner_coeff.health = 0.75;

  melee_attack->base_dd_multiplier *= 1.44;

  special_action = new axe_toss_t( this, "" );
}

action_t* felguard_pet_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "legion_strike" )
    return new legion_strike_t( this, options_str );
  if ( name == "felstorm" )
    return new felstorm_t( this, options_str );
  if ( name == "axe_toss" )
    return new axe_toss_t( this, options_str );

  return warlock_pet_t::create_action( name, options_str );
}

/// Felguard End

/// Wild Imp Begin

wild_imp_pet_t::wild_imp_pet_t( warlock_t* owner )
  : warlock_pet_t( owner, "wild_imp", PET_WILD_IMP, true ), firebolt( nullptr ), gcd_wait_event( nullptr ), is_hog_imp( true ), power_siphon( false ), imploded( false ), isolated_imploded( false ), demoniac_proc( false )
{
  npc_id = owner->warlock_base.wild_imp->effectN( 1 ).misc_value1();

  // NOTE: 2026-07-11 Wild Imps do not trigger Hellbent Commander on arise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  // Manually handle the Wild Imps contribution to Hellbent Commander on demise to replicate its bugged behavior
  pet_triggers.hellbent_commander_demise &= !bugs;

  resource_regeneration = regen_type::DISABLED;
  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 0.6; // not validated
  owner_coeff.sp_from_sp = 1.2;
  owner_coeff.health = 0.15;

  // Each Wild Imp has its own PRD accumulator, reset to 0 on arise
  if ( owner->talents.infernal_rapidity.ok() )
    prd_rng_infernal_rapidity = get_accumulated_rng( "infernal_rapidity_i" + std::to_string( actor_index ), owner->prd_rng.infernal_rapidity_prd_c_value );
}

struct fel_firebolt_t : public warlock_pet_spell_t
{
  fel_firebolt_t* twin = nullptr;
  const bool is_twin;
  mutable bool target_cache_unstable_soul_state = false;
  bool triggers_isolated_implosion = false;

  fel_firebolt_t( warlock_pet_t* p, bool _is_twin = false )
    : warlock_pet_spell_t( "fel_firebolt", p, p->find_spell( 104318 ) ),
    is_twin( _is_twin )
  {
    aoe = 0;
    if ( !is_twin )
    {
      repeating = true;

      if ( p->o()->talents.infernal_rapidity.ok() )
        twin = new fel_firebolt_t( p, true );
    }
    else
    {
      background = dual = proc = true;
      base_costs[ RESOURCE_ENERGY ] = 0;
      base_dd_multiplier *= p->o()->talents.infernal_rapidity->effectN( 2 ).percent();
    }
  }

  void schedule_execute( action_state_t* execute_state ) override
  {
    // We may not be able to execute anything, so reset executing here before we are going to
    // schedule anything else.
    if ( !is_twin )
    {
      player->executing = nullptr;

      auto imp = debug_cast<wild_imp_pet_t*>( player );
      if ( player->buffs.movement->check() || player->buffs.stunned->check() || !imp->can_be_consumed() )
        return;
    }

    warlock_pet_spell_t::schedule_execute( execute_state );
  }

  int n_targets() const override
  {
    if ( p()->buffs.unstable_soul->check() )
    {
      assert( warlock_pet_spell_t::n_targets() == 0 );
      return as<int>( p()->o()->talents.unstable_soul_buff->effectN( 2 ).base_value() ) + 1;
    }
    else
    {
      return warlock_pet_spell_t::n_targets();
    }
  }

  size_t available_targets( std::vector<player_t*>& tl ) const override
  {
    warlock_pet_spell_t::available_targets( tl );

    // If there is more than one target, Unstable Soul always fires all extra hits,
    // even if some targets are hit multiple times
    if ( p()->buffs.unstable_soul->check() )
    {
      const int n_tar = n_targets();
      const size_t og_tar_count = tl.size();

      if ( n_tar > 1 && og_tar_count > 1 && og_tar_count < as<size_t>( n_tar ) )
      {
        size_t remaining_tar = as<size_t>( n_tar ) - og_tar_count;

        tl.reserve( as<size_t>( n_tar ) );
        while ( remaining_tar >= og_tar_count )
        {
          for ( size_t i = 0; i < og_tar_count; ++i )
            tl.push_back( tl[ i ] );

          remaining_tar -= og_tar_count;
        }

        if ( remaining_tar > 0 )
        {
          std::vector<player_t*> shuff_tar( tl.begin(), tl.begin() + og_tar_count );
          rng().shuffle( shuff_tar.begin(), shuff_tar.end() );

          for ( size_t i = 0; i < remaining_tar; ++i )
            tl.push_back( shuff_tar[ i ] );
        }
      }
    }

    return tl.size();
  }

  std::vector<player_t*>& target_list() const override
  {
    // Invalidate the target cache whenever the current Unstable Soul buff state differs from the cached one,
    // since available_targets() builds a different target list depending on whether the buff is active or not.
    const bool unstable_soul_buff = p()->buffs.unstable_soul->check();
    if ( target_cache_unstable_soul_state != unstable_soul_buff )
    {
      target_cache.is_valid = false;
      target_cache_unstable_soul_state = unstable_soul_buff;
    }

    return warlock_pet_spell_t::target_list();
  }

  void execute() override
  {
    player_t* ffb_target = target;

    triggers_isolated_implosion = false;

    warlock_pet_spell_t::execute();

    // NOTE: 2026-07-18 Infernal Rapidity cannot proc from the last Fel Firebolt cast of a Wild Imp if that Wild Imp also triggers Isolated Implosion (bug)
    if ( p()->o()->talents.infernal_rapidity.ok() && ( !p()->bugs || !triggers_isolated_implosion ) )
    {
      // Extra Fel Firebolts from Infernal Rapidity cannot proc Infernal Rapidity again, but they still roll and advance the accumulator (bug?)
      if ( p()->bugs ? debug_cast<wild_imp_pet_t*>( p() )->prd_rng_infernal_rapidity->trigger() : ( twin != nullptr && rng().roll( p()->o()->talents.infernal_rapidity->effectN( 1 ).percent() ) ) )
      {
        if ( twin != nullptr )
        {
          p()->o()->procs.infernal_rapidity->occur();
          twin->execute_on_target( ffb_target );
        }
      }
    }
  }

  void consume_resource() override
  {
    player_t* ffb_target = target;

    warlock_pet_spell_t::consume_resource();

    // Imp dies if it cannot cast
    if ( player->resources.current[ RESOURCE_ENERGY ] < cost() )
    {
      auto imp = debug_cast<warlock::pets::demonology::wild_imp_pet_t*>( player );
      if ( !imp->power_siphon && !imp->imploded && p()->o()->active_4pc<MID2>() && imp->o()->prd_rng.isolated_implosion->trigger() )
        triggers_isolated_implosion = true;

      make_event( sim, 0_ms, [ imp = imp, imp_target = ffb_target, isolated_implosion_proc = triggers_isolated_implosion, spawn_index = imp->actor_spawn_index ] {
        if ( !imp->is_spawn_alive( spawn_index ) )
          return;

        if ( isolated_implosion_proc )
        {
          // NOTE: 2026-07-11 Isolated Imploded imps cannot trigger Demoniac (bug)
          imp->demoniac_proc = !imp->o()->bugs && imp->o()->talents.demoniac.ok() && imp->o()->prd_rng.demoniac_imp_fade->trigger();
          helpers::trigger_isolated_implosion( imp->o(), imp, imp_target );
        }
        else if ( !imp->imploded && !imp->isolated_imploded && !imp->power_siphon )
        {
          // Do not dismiss if Wild Imp is already marked for Implosion / Isolated Implosion / Power Siphon
          imp->demoniac_proc = imp->o()->talents.demoniac.ok() && imp->o()->prd_rng.demoniac_imp_fade->trigger();
          // Wild Imps dying from lack of energy despawn ~100ms after their last cast, or ~500ms if they proc Demoniac
          const timespan_t despawn_delay = imp->demoniac_proc ? 500_ms : 100_ms;
          make_event( imp->o()->sim, despawn_delay, [ imp, spawn_index = imp->actor_spawn_index ]() {
            if ( imp->is_spawn_alive( spawn_index ) )
              imp->dismiss();
          } );
        }
      } );
    }
  }
};

void wild_imp_pet_t::create_actions()
{
  warlock_pet_t::create_actions();

  firebolt = new fel_firebolt_t( this );
}

void wild_imp_pet_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  resources.base[ RESOURCE_ENERGY ] = 100;
  resources.base_regen_per_second[ RESOURCE_ENERGY ] = 0;
}

// Whether this Wild Imp can still be consumed by Power Siphon / Implosion: not already marked for
// Power Siphon / Implosion / Isolated Implosion, and not dying from lack of energy (pending delayed despawn)
bool wild_imp_pet_t::can_be_consumed() const
{
  if ( is_sleeping() || power_siphon || imploded || isolated_imploded )
    return false;

  return resources.current[ RESOURCE_ENERGY ] >= firebolt->cost();
}

void wild_imp_pet_t::create_buffs()
{
  warlock_pet_t::create_buffs();

  // Resume casting once a stun ends
  player_t::buffs.stunned->add_stack_change_callback( [ this ]( buff_t*, int, int cur ) {
    if ( cur == 0 )
      reschedule_firebolt();
  } );
}

void wild_imp_pet_t::reschedule_firebolt()
{
  if ( executing || gcd_wait_event || !can_be_consumed() || player_t::buffs.movement->check() || player_t::buffs.stunned->check() )
    return;

  timespan_t gcd_adjust = gcd_ready - sim->current_time();
  if ( gcd_adjust > 0_ms )
  {
    gcd_wait_event = make_event( sim, gcd_adjust, [ this ]() {
      gcd_wait_event = nullptr;
      reschedule_firebolt();
    } );
  }
  else
  {
    firebolt->set_target( o()->target );
    firebolt->schedule_execute();
  }
}

void wild_imp_pet_t::schedule_ready( timespan_t /* delta_time */, bool /* waiting */ )
{
  // Clear the finished foreground action, as player_t::schedule_ready() would do
  if ( executing && !executing->execute_event )
    executing = nullptr;

  reschedule_firebolt();
}

void wild_imp_pet_t::acquire_target( retarget_source event, player_t* context )
{
  warlock_pet_t::acquire_target( event, context );
  // Resume casting if the previous attempt found no valid target (on arise, the imp state is not reset yet)
  if ( event != retarget_source::SELF_ARISE )
    reschedule_firebolt();
}

void wild_imp_pet_t::finish_moving()
{
  warlock_pet_t::finish_moving();

  reschedule_firebolt();
}

void wild_imp_pet_t::arise()
{
  // Wild Imps are summoned on the first free slot of a fixed grid within 3 yards of the warlock.
  // Not modeled, since using the distance of the warlock is a good approximation
  warlock_pet_t::arise();

  is_hog_imp = ( duration == o()->warlock_base.wild_imp->duration() ); // TODO: Only valid because duration diff, look for a safer way
  power_siphon = false;
  imploded = false;
  isolated_imploded = false;
  demoniac_proc = false;

  // Each Wild Imp has its own PRD accumulator, reset to 0 on arise
  if ( o()->talents.infernal_rapidity.ok() )
    prd_rng_infernal_rapidity->reset( reset_type_e::COMBAT );

  o()->buffs.wild_imps->trigger();

  if ( o()->talents.summon_demonic_tyrant.ok() )
  {
    for ( auto t : o()->warlock_pet_list.demonic_tyrants )
    {
      if ( t->is_active() )
        t->buffs.demonic_power->trigger();
    }
  }

  // Set initial timers for Infernal Command buff / Improved Demonic Tactics sequence of events
  periodic_update_ev_ts = sim->current_time() + 5045_ms;
  periodic_update_ev_offset = o()->pet_periodic_update_shared_offset;

  // Start casting fel firebolts
  reschedule_firebolt();
}

void wild_imp_pet_t::demise()
{
  event_t::cancel( gcd_wait_event );

  if ( !current.sleeping )
  {
    o()->buffs.wild_imps->decrement();

    buffs.imp_gang_boss->expire();

    buffs.unstable_soul->expire();

    buffs.infernal_command->expire();

    if ( o()->talents.summon_demonic_tyrant.ok() )
    {
      for ( auto t : o()->warlock_pet_list.demonic_tyrants )
      {
        // NOTE: 2026-07-11 Imploded Wild Imps do not subtract stacks from Demonic Power buff (bug?)
        if ( t->is_active() && ( !bugs || !imploded ) )
          t->buffs.demonic_power->decrement();
      }
    }

    if ( o()->talents.demoniac.ok() )
    {
      if ( !power_siphon )
      {
        if ( imploded )
        {
          if ( o()->flat_rng.demoniac_imp_implosion->trigger() )
          {
            o()->buffs.demonic_core->trigger();
            o()->procs.demonic_core_imps_implosion->occur();
          }
        }
        else if ( demoniac_proc )
        {
          o()->buffs.demonic_core->trigger();
          o()->procs.demonic_core_imps_fade->occur();
        }
      }
    }

    // Manual handling of Hellbent Commander buff for Wild Imps
    // NOTE: 2026-07-11 Wild Imps are currently bugged when updating Hellbent Commander stacks on demise:
    // If imploded, imps summoned via HoG decrease one stack each, while those summoned via Inner Demons,
    // Spiteful Reconstitution, or To Hell and Back do not decrease any stacks.
    // If the imps demise normally or are sacrificed with Power Siphon, HoG imps decrease two stacks each,
    // while all other imps decrease one stack each.
    // Hellbent Commander's stacks are updated to their correct value on each heartbeat update.
    if ( bugs && o()->talents.hellbent_commander.ok() )
    {
      if ( imploded )
      {
        if ( is_hog_imp )
          o()->buffs.hellbent_commander->decrement();
      }
      else
      {
        if ( is_hog_imp )
          o()->buffs.hellbent_commander->decrement( 2 );
        else
          o()->buffs.hellbent_commander->decrement();
      }
    }

    if ( expiration )
      event_t::cancel( expiration );
  }

  warlock_pet_t::demise();
}

double wild_imp_pet_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  m *= 1.0 + buffs.imp_gang_boss->check_value();

  m *= 1.0 + buffs.unstable_soul->check_value();

  return m;
}

/// Wild Imp End

/// Dreadstalker Begin

dreadstalker_t::dreadstalker_t( warlock_t* owner ) : warlock_pet_t( owner, "dreadstalker", PET_DREADSTALKER, true )
{
  npc_id = owner->talents.call_dreadstalkers_summon_1->effectN( 1 ).misc_value1();

  action_list_str = "leap/travel/dreadbite";
  resource_regeneration  = regen_type::DISABLED;

  // NOTE: 2026-07-11 Dreadstalkers do not trigger Hellbent Commander on arise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;

  // 2026-08-26: Validated coefficient
  owner_coeff.ap_from_sp = 1.06769;
  owner_coeff.sp_from_sp = 1.3; // not validated
  owner_coeff.health = 0.4;

  melee_on_summon = false;
  server_action_delay = 0_ms; // Will be set when spawning Dreadstalkers to ensure pets are synced on delay
}

dreadstalker_t::dreadstalker_t( warlock_t* owner, util::string_view pet_name, pet_e pet_type )
  : warlock_pet_t( owner, pet_name, pet_type, true )
{
  npc_id = owner->talents.call_dreadstalkers_summon_1->effectN( 1 ).misc_value1();

  action_list_str = "leap/travel/dreadbite";
  resource_regeneration  = regen_type::DISABLED;

  // NOTE: 2026-07-11 Dreadstalkers do not trigger Hellbent Commander on arise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;

  // 2026-08-26: Validated coefficient
  owner_coeff.ap_from_sp = 1.06769;
  owner_coeff.sp_from_sp = 1.3; // not validated
  owner_coeff.health = 0.4;
}

struct dreadbite_t : public warlock_pet_melee_attack_t
{
  dreadbite_t( warlock_pet_t* p ) : warlock_pet_melee_attack_t( "Dreadbite", p, p->find_spell( 271971 ) )
  {
    weapon = &( p->main_hand_weapon );

    if ( p->o()->talents.dreadlash.ok() )
    {
      aoe = -1;
      reduced_aoe_targets = 5; // TOCHECK regularly. 2026-12-09: Confirmed reduced beyond 5 targets, with no unreduced target
      radius = 8.0;

      base_dd_multiplier *= 1.0 + p->o()->talents.dreadlash->effectN( 1 ).percent();
    }
  }

  bool ready() override
  {
    if ( debug_cast< dreadstalker_t* >( p() )->dreadbite_executes <= 0 )
      return false;

    return warlock_pet_melee_attack_t::ready();
  }

  void execute() override
  {
    warlock_pet_melee_attack_t::execute();

    debug_cast< dreadstalker_t* >( p() )->dreadbite_executes--;
  }

  void impact( action_state_t* s ) override
  {
    warlock_pet_melee_attack_t::impact( s );

    if ( p()->o()->talents.blighted_maw.ok() && result_is_hit( s->result ) )
    {
      auto amount = s->result_amount;
      amount *= p()->o()->talents.blighted_maw->effectN( 1 ).percent();

      p()->o()->proc_actions.blighted_maw->execute_on_target( s->target, amount );
    }
  }
};

// Carnivorous Stalkers talent handling requires special version of melee attack
struct dreadstalker_melee_t : warlock_pet_melee_t
{
  dreadstalker_melee_t( warlock_pet_t* p, double wm, const char* name = "melee" ) :
    warlock_pet_melee_t ( p, wm, name )
  { }

  void execute() override
  {
    warlock_pet_melee_t::execute();

    if ( p()->o()->talents.carnivorous_stalkers.ok() && p()->o()->flat_rng.carnivorous_stalkers->trigger() )
    {
      debug_cast<dreadstalker_t*>( p() )->dreadbite_executes++;
      p()->o()->procs.carnivorous_stalkers->occur();
      if ( p()->readying )
      {
        event_t::cancel( p()->readying );
        p()->schedule_ready();
      }
    }
  }
};

void dreadstalker_t::queue_dreadbite()
{
  dreadbite_executes++;

  if ( !readying && !channeling && !executing )
    schedule_ready();

  if ( readying )
  {
    event_t::cancel( readying );
    schedule_ready();
  }
}

struct dreadstalker_leap_t : warlock_pet_t::travel_t
{
  dreadstalker_leap_t( dreadstalker_t* p ) : warlock_pet_t::travel_t( p, "leap" )
  {
    speed = 33.17; // This speed value will be updated in the 'schedule_execute', since leap speed have some variation with distance
  }

  void schedule_execute( action_state_t* s ) override
  {
    debug_cast<warlock_pet_t*>( player )->melee_attack->cancel();

    // The dreadstalkers' travel speed is not constant, since it has a certain acceleration
    // The average speed for various distances is extracted from the ingame behavior and the rest is interpolated, thus obtaining a lookup table
    // 2025-04-06: lookup_table for speeds in [5-40]yd TO 1yd range (there should be no distance values outside this range, but we will handle them just in case)
    const size_t distance_st = static_cast<size_t>( player->current.distance + 0.5 );
    const std::array<double, 36> lookup_table_speed = {
                                  14.81, 15.50, 16.42, 18.89, 20.73, 22.19, // [ 5yd-10yd]
      23.41, 24.45, 25.36, 26.17, 26.89, 27.55, 28.15, 28.70, 29.21, 29.69, // [11yd-20yd]
      30.13, 30.54, 30.94, 31.31, 31.66, 31.99, 32.30, 32.61, 32.89, 33.17, // [21yd-30yd]
      33.43, 33.69, 33.93, 34.17, 34.40, 34.61, 34.83, 35.03, 35.23, 35.42  // [31yd-40yd]
    };
    speed = lookup_table_speed[ std::min( std::max( distance_st, as<size_t>( 5 ) ), as<size_t>( 40 ) ) - as<size_t>( 5 ) ];

    warlock_pet_t::travel_t::schedule_execute( s );
  }

  bool ready() override
  {
    // Dreadstalkers do not leap when summoned too close to the target. In addition, the leap can only occur once.
    return ( ( !debug_cast<dreadstalker_t*>( player )->melee_on_summon ) && ( debug_cast<dreadstalker_t*>( player )->leap_executes > 0 ) && ( warlock_pet_t::travel_t::ready() ) );
  }

  void execute() override
  {
    warlock_pet_t::travel_t::execute();

    // There is an observed delay of up to 1 second before a melee attack begins again for pets after a movement action like the leap (possibly server tick?)
    make_event( sim, debug_cast<dreadstalker_t*>( player )->server_action_delay, [ this ]{
      debug_cast<warlock_pet_t*>( player )->melee_attack->reset();
      debug_cast<warlock_pet_t*>( player )->melee_attack->set_target( player->target );
      debug_cast<warlock_pet_t*>( player )->melee_attack->schedule_execute();
    } );

    debug_cast<dreadstalker_t*>( player )->leap_executes--;
  }
};

void dreadstalker_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();
  resources.base[ RESOURCE_ENERGY ] = 0;
  resources.base_regen_per_second[ RESOURCE_ENERGY ] = 0;
  melee_attack = new dreadstalker_melee_t( this, 0.96 ); // TOCHECK: This number may require tweaking if the AP coeff changes
}

void dreadstalker_t::arise()
{
  if ( o()->get_player_distance( *target ) <= 5.0 )
    melee_on_summon = true; // Within this range, Dreadstalkers will not do a leap, so they immediately start using auto attacks
  else
    melee_on_summon = false; // Dreadstalkers leap from the player location to target, which has a non-negligible travel time

  warlock_pet_t::arise();

  o()->buffs.dreadstalkers->trigger();

  if ( o()->talents.summon_demonic_tyrant.ok() )
  {
    for ( auto t : o()->warlock_pet_list.demonic_tyrants )
    {
      if ( t->is_active() )
        t->buffs.demonic_power->trigger();
    }
  }

  if ( o()->talents.flametouched.ok() )
    buffs.flametouched->trigger();

  dreadbite_executes = 1;

  leap_executes = 1;
}

void dreadstalker_t::demise()
{
  if ( !current.sleeping )
  {
    o()->buffs.dreadstalkers->decrement();

    if ( o()->talents.summon_demonic_tyrant.ok() )
    {
      for ( auto t : o()->warlock_pet_list.demonic_tyrants )
      {
        if ( t->is_active() )
          t->buffs.demonic_power->decrement();
      }
    }

    if ( o()->talents.demoniac.ok() )
    {
      bool success = o()->buffs.demonic_core->trigger( 1, buff_t::DEFAULT_VALUE(), o()->talents.demonic_core_spell->effectN( 2 ).percent() );
      if ( success )
        o()->procs.demonic_core_dogs->occur();
    }
  }

  warlock_pet_t::demise();
}

double dreadstalker_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  // NOTE: 2026-08-27 The MID1 4pc damage increase does not apply in-game; its duration increase still works (bug)
  if ( !o()->bugs && o()->active_4pc<MID1>() )
    m *= 1.0 + o()->tier.wl_demonology_12_0_class_set_4pc->effectN( 1 ).percent();

  return m;
}

double dreadstalker_t::composite_melee_crit_chance() const
{
  double m = warlock_pet_t::composite_melee_crit_chance();

  if ( buffs.flametouched->check() )
    m += buffs.flametouched->data().effectN( 2 ).percent();

  return m;
}

double dreadstalker_t::composite_spell_crit_chance() const
{
  double m = warlock_pet_t::composite_spell_crit_chance();

  if ( buffs.flametouched->check() )
    m += buffs.flametouched->data().effectN( 2 ).percent();

  return m;
}

timespan_t dreadstalker_t::available() const
{
  // Dreadstalker does not need to wake up after it has travelled and done its Dreadbite
  return sim->expected_iteration_time * 2;
}

action_t* dreadstalker_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "dreadbite" )
    return new dreadbite_t( this );
  if ( name == "leap" )
    return new dreadstalker_leap_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

/// Dreadstalker End

/// Vilefiend Begin

vilefiend_t::vilefiend_t( warlock_t* owner )
  : warlock_simple_pet_t( owner, "vilefiend", PET_VILEFIEND )
{
  if ( owner->talents.mark_of_shatug.ok() )
  {
    npc_id = owner->talents.gloomhound->effectN( 1 ).misc_value1();
    npc_suffix = "vilefiend";
    // 2026-08-26: Validated coefficients
    // Gloomhound does 35% more damage than the other variants
    owner_coeff.ap_from_sp = 0.6075;
    owner_coeff.sp_from_sp = 2.619;
  }
  else if ( owner->talents.mark_of_fharg.ok() )
  {
    npc_id = owner->talents.charhound->effectN( 1 ).misc_value1();
    npc_suffix = "vilefiend";
    // 2026-08-26: Validated coefficients
    owner_coeff.ap_from_sp = 0.45;
    owner_coeff.sp_from_sp = 1.94;
  }
  else
  {
    npc_id = owner->talents.vilefiend->effectN( 1 ).misc_value1();
    // NOTE: 2026-07-11 Regular Vilefiends do not trigger Hellbent Commander on heartbeat (bug?)
    pet_triggers.hellbent_commander_heartbeat &= !bugs;
    // 2026-08-26: Validated coefficients
    owner_coeff.ap_from_sp = 0.45;
    owner_coeff.sp_from_sp = 1.94;
  }

  // NOTE: 2026-07-11 Vilefiends do not trigger Hellbent Commander on demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_demise &= !bugs;

  action_list_str = "bile_spit";
  action_list_str += "/travel";
  action_list_str += "/headbutt";

  owner_coeff.health = 0.75;

  bile_spit_executes = 1; // Only one Bile Spit per summon
}

struct gloom_slash_t : public warlock_pet_spell_t
{
  gloom_slash_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Gloom Slash", p, p->o()->talents.gloom_slash )
  { background = dual = true; }
};

struct vilefiend_melee_t : public warlock_pet_melee_t
{
  gloom_slash_t* gloom;

  vilefiend_melee_t( warlock_pet_t* p, double wm, const char* name = "melee" )
    : warlock_pet_melee_t( p, wm, name )
  {
    gloom = new gloom_slash_t( p );
  }

  bool can_swing() const override
  {
    auto vf = debug_cast<const vilefiend_t*>( p() );
    // NOTE: 2026-12-12 Vilefiends summoned within melee range keep auto attacking while casting Bile Spit
    bool casting_bile_spit = player->executing && player->executing->id == vf->o()->talents.bile_spit->id();

    return warlock_pet_melee_t::can_swing() || ( vf->melee_on_summon && casting_bile_spit );
  }

  void impact( action_state_t* s ) override
  {
    warlock_pet_melee_t::impact( s );

    // Gloom Slash is triggered by each melee swing that actually happens
    if ( debug_cast<vilefiend_t*>( p() )->mark_of_shatug->check() )
      gloom->execute_on_target( s->target );
  }
};

struct bile_spit_t : public warlock_pet_spell_t
{
  bile_spit_t( warlock_pet_t* p ) : warlock_pet_spell_t( "Bile Spit", p, p->o()->talents.bile_spit )
  {
    tick_may_crit = false;
    hasted_ticks  = false;
  }

  bool ready() override
  {
    if ( debug_cast< vilefiend_t* >( p() )->bile_spit_executes <= 0 )
      return false;

    return warlock_pet_spell_t::ready();
  }

  // NOTE: 2026-02-17 Bile Spit spell cast time is not affected by any haste effects
  double execute_time_pct_multiplier() const override
  { return 1.0; }

  void execute() override
  {
    warlock_pet_spell_t::execute();

    debug_cast< vilefiend_t* >( p() )->bile_spit_executes--;
  }
};

struct headbutt_t : public warlock_pet_melee_attack_t
{
  gloom_slash_t* gloom;

  headbutt_t( warlock_pet_t* p ) : warlock_pet_melee_attack_t( "Headbutt", p, p->o()->talents.headbutt )
  {
    // Headbutt has no cooldown in spell data, its usage is controlled by a randomized cooldown started on summon and on each use
    cooldown->duration = 0_ms;

    gloom = new gloom_slash_t( p );
  }

  void execute() override
  {
    player_t* hbtt_target = target;

    warlock_pet_melee_attack_t::execute();

    // NOTE: 2026-12-12 In-game, Headbutt is used every ~4.4s on average (from summon and between uses), regardless of distance
    cooldown->start( timespan_t::from_millis( rng().gauss( 4440.0, 640.0 ) ) );

    if ( debug_cast<vilefiend_t*>( p() )->mark_of_shatug->check() )
      gloom->execute_on_target( hbtt_target );
  }
};

struct infernal_presence_t : public warlock_pet_spell_t
{
  infernal_presence_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Infernal Presence", p, p->o()->talents.infernal_presence_dmg )
  {
    background = true;
    aoe = -1;
  }
};

void vilefiend_t::init_base_stats()
{
  warlock_simple_pet_t::init_base_stats();

  melee_attack = new vilefiend_melee_t( this, 2.0 );

  special_ability = new headbutt_t( this );
}

void vilefiend_t::create_buffs()
{
  warlock_simple_pet_t::create_buffs();

  mark_of_shatug = make_buff<buff_t>( this, "mark_of_shatug", o()->talents.mark_of_shatug )
                       ->set_proc_callbacks( false );

  mark_of_fharg = make_buff<buff_t>( this, "mark_of_fharg", o()->talents.mark_of_fharg )
                      ->set_proc_callbacks( false );

  auto damage = new infernal_presence_t( this );

  infernal_presence = make_buff<buff_t>( this, "infernal_presence", o()->talents.infernal_presence )
                               ->set_tick_behavior( buff_tick_behavior::REFRESH )
                               ->set_tick_callback( [ damage, this ]( buff_t*, int, timespan_t ) {
                                 // Infernal Presence only deals damage once the Charhound is within its radius of the target
                                 if ( target && current.distance <= ( damage->radius + target->combat_reach ) )
                                   damage->execute_on_target( target );
                               } );

  infernal_presence->quiet = true;
}

struct vilefiend_travel_t : public warlock_pet_t::travel_t
{
  vilefiend_travel_t( warlock_pet_t* p ) : warlock_pet_t::travel_t( p )
  {
    speed = 55.0;
  }

  timespan_t execute_time() const override
  {
    return warlock_pet_t::travel_t::execute_time() + 320_ms;
  }

  bool ready() override
  {
    return !debug_cast<warlock_pet_t*>( player )->melee_on_summon && warlock_pet_t::travel_t::ready();
  }

  void execute() override
  {
    warlock_pet_t::travel_t::execute();

    auto pet = debug_cast<warlock_pet_t*>( player );
    if ( !pet->melee_attack->execute_event )
    {
      pet->melee_attack->reset();
      pet->melee_attack->set_target( pet->target );
      pet->melee_attack->schedule_execute();
    }
  }
};

void vilefiend_t::arise()
{
  // Vilefiends are summoned in rows behind the warlock, further back the more imps are active
  const double rows = std::min( 3.0, std::floor( o()->warlock_pet_list.wild_imps.n_active_pets() / 6.0 ) );
  current.distance = o()->get_player_distance( *target ) + 3.0 * ( 1.0 + rows );

  // Vilefiends summoned within melee range auto attack immediately, otherwise they start once they reach the target
  melee_on_summon = current.distance <= 5.0;
  if ( !melee_on_summon )
    melee_attack->reset();

  warlock_simple_pet_t::arise();

  // First Headbutt is also delayed from summon (randomized cooldown)
  special_ability->cooldown->start( timespan_t::from_millis( rng().gauss( 4440.0, 640.0 ) ) );

  bile_spit_executes = 1;

  o()->buffs.vilefiend->trigger();

  if ( o()->talents.mark_of_shatug.ok() )
    mark_of_shatug->trigger();

  if ( o()->talents.mark_of_fharg.ok() )
  {
    mark_of_fharg->trigger();
    infernal_presence->trigger();
  }
}

void vilefiend_t::demise()
{
  if ( !current.sleeping )
    o()->buffs.vilefiend->decrement();

  warlock_simple_pet_t::demise();
}

action_t* vilefiend_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "bile_spit" )
    return new bile_spit_t( this );
  if ( name == "headbutt" )
    return new headbutt_t( this );
  if ( name == "travel" )
    return new vilefiend_travel_t( this );

  return warlock_simple_pet_t::create_action( name, options_str );
}

/// Vilefiend End

/// Demonic Tyrant Begin

demonic_tyrant_t::demonic_tyrant_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_DEMONIC_TYRANT, true )
{
  npc_id = owner->talents.summon_demonic_tyrant->effectN( owner->talents.antoran_armaments.ok() ? 4 : 1 ).misc_value1();

  // NOTE: 2026-07-11 Demonic Tyrant does not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;
  // NOTE: 2026-12-12 Demonic Tyrant (melee version) does not count toward Sacrificed Souls (caster version does) (bug?)
  if ( o()->talents.antoran_armaments.ok() )
    pet_triggers.sacrificed_souls &= !bugs;

  // Demonic Tyrant is summoned 5 yards in front of the warlock, to the left
  set_diagonal_spawn( owner->talents.summon_demonic_tyrant->effectN( owner->talents.antoran_armaments.ok() ? 4 : 1 ).radius() );

  resource_regeneration = regen_type::DISABLED;
  if ( o()->talents.antoran_armaments.ok() )
    action_list_str = "leap/travel/burning_cleave";
  else
    action_list_str = "demonfire";

  melee_on_summon = false;
}

struct demonfire_t : public warlock_pet_spell_t
{
  demonfire_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_spell_t( "Demonfire", p, p->find_spell( 270481 ) )
  { parse_options( options_str ); }
};

struct burning_cleave_t : public warlock_pet_spell_t
{
  burning_cleave_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_spell_t( "Burning Cleave", p, p->find_spell( 1264093 ) )
  {
    parse_options( options_str );

    // Actually just an auto attack with a 2s swing time. Simplifying the code doing it this way.
    trigger_gcd = 2_s;
    min_gcd = 0_s;

    weapon = &( p->main_hand_weapon );

    aoe = -1;
    reduced_aoe_targets = as<int>( data().effectN( 2 ).base_value() );
    // NOTE: 2026-12-09 One target takes unreduced damage (observed at 20 targets)
    full_amount_targets = 1;
  }
};

struct demonic_tyrant_leap_t : warlock_pet_t::travel_t
{
  demonic_tyrant_leap_t( demonic_tyrant_t* p ) : warlock_pet_t::travel_t( p, "leap" )
  {
    speed = 60.0;
  }

  bool ready() override
  {
    // Demonic Tyrants do not leap when summoned too close to the target. In addition, the leap can only occur once.
    return ( ( !debug_cast<demonic_tyrant_t*>( player )->melee_on_summon ) && ( debug_cast<demonic_tyrant_t*>( player )->leap_executes > 0 ) && ( warlock_pet_t::travel_t::ready() ) );
  }

  timespan_t execute_time() const override
  {
    // NOTE: 2026-12-12 Demonic Tyrant waits a short time before leaping quickly to the target
    return warlock_pet_t::travel_t::execute_time() + 400_ms;
  }

  void execute() override
  {
    warlock_pet_t::travel_t::execute();

    // Demonic Tyrant does not use auto attacks, so there is no need to schedule new ones

    debug_cast<demonic_tyrant_t*>( player )->leap_executes--;
  }
};

action_t* demonic_tyrant_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "demonfire" )
    return new demonfire_t( this, options_str );
  if ( name == "burning_cleave" )
    return new burning_cleave_t( this, options_str );
  if ( name == "leap" )
    return new demonic_tyrant_leap_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

void demonic_tyrant_t::arise()
{
  if ( spawn_distance( target ) <= 5.0 )
    melee_on_summon = true; // Within this range, Demonic Tyrant will not do a leap, so it immediately starts to attack
  else
    melee_on_summon = false; // Demonic Tyrant leaps from its summon location to target, which has a non-negligible travel time

  warlock_pet_t::arise();

  // Already in melee range, so no travel is needed before the first attack
  if ( o()->talents.antoran_armaments.ok() && melee_on_summon )
    current.distance = 1.0;

  // Set initial timers for Improved Demonic Tactics sequence of events
  periodic_update_ev_ts = sim->current_time() + 5045_ms;
  periodic_update_ev_offset = o()->pet_periodic_update_shared_offset;

  leap_executes = 1;
}

double demonic_tyrant_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  m *= 1.0 + buffs.demonic_power->check_stack_value();

  return m;
}

/// Demonic Tyrant End

/// Doomguard Begin

struct doom_bolt_volley_t : public warlock_pet_spell_t
{
  doom_bolt_volley_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Doom Bolt Volley", p, p->o()->talents.doom_bolt_volley )
  {
    radius = p->o()->talents.doom_bolt_volley->effectN( 2 ).base_value();
  }
};

doomguard_t::doomguard_t( warlock_t* owner )
  : warlock_simple_pet_t( owner, "doomguard", PET_DOOMGUARD )
{
  npc_id = owner->talents.summon_doomguard->effectN( 1 ).misc_value1();

  // Doomguard is summoned 5 yards in front of the warlock, to the left
  set_diagonal_spawn( owner->talents.summon_doomguard->effectN( 1 ).radius() );

  // NOTE: 2026-07-11 Doomguard does not trigger Hellbent Commander on arise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  // NOTE: 2026-12-12 Doomguard does not count toward Sacrificed Souls (bug?)
  pet_triggers.sacrificed_souls &= !bugs;

  action_list_str = "doom_bolt_volley";

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 1.0; // not validated
  owner_coeff.sp_from_sp = 1.0;
  owner_coeff.health = 0.75;
}

void doomguard_t::init_base_stats()
{
  warlock_simple_pet_t::init_base_stats();

  special_ability = new doom_bolt_volley_t( this );
}

action_t* doomguard_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "doom_bolt_volley" )
    return new doom_bolt_volley_t( this );

  return warlock_simple_pet_t::create_action( name, options_str );
}

void doomguard_t::arise()
{
  warlock_simple_pet_t::arise();

  o()->buffs.doomguard->trigger();
}

void doomguard_t::demise()
{
  if ( !current.sleeping )
    o()->buffs.doomguard->decrement();

  warlock_simple_pet_t::demise();
}

/// Doomguard End

/// Grimoire: Imp Lord Begin

struct greater_felbolt_t : public warlock_pet_spell_t
{
  greater_felbolt_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_spell_t( "Greater Felbolt", p, p->find_spell( 1277116 ) )
  { parse_options( options_str ); }

  void execute() override
  {
    warlock_pet_spell_t::execute();

    // NOTE: 2026-12-12 Imp Lord waits a short time before starting the next cast, even with enough energy
    cooldown->start( 130_ms );
  }
};

grimoire_imp_lord_t::grimoire_imp_lord_t( warlock_t* owner )
  : warlock_pet_t( owner, "grimoire_imp_lord", PET_SERVICE_IMP ),
    max_energy_threshold( 133 ) // Empirical in-game value: usable at 125 energy, but the pet reacts with certain delay
{
  npc_id = owner->talents.grimoire_imp_lord->effectN( 2 ).misc_value1();
  npc_suffix = "grimoire";

  // NOTE: 2026-07-11 Grimoire: Imp Lord does not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;
  // NOTE: 2026-12-12 Grimoire: Imp Lord does not count toward Sacrificed Souls (bug?)
  pet_triggers.sacrificed_souls &= !bugs;

  action_list_str = "greater_felbolt,if=energy>=" + util::to_string( max_energy_threshold );
}

void grimoire_imp_lord_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  resources.base[ RESOURCE_ENERGY ] = 200;
  resources.base_regen_per_second[ RESOURCE_ENERGY ] = 10;

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 1.375; // not validated
  owner_coeff.sp_from_sp = 2.75;
  owner_coeff.health = 0.45;

  greater_felbolt_cd = get_cooldown( "greater_felbolt" );
}

action_t* grimoire_imp_lord_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "greater_felbolt" )
    return new greater_felbolt_t( this, options_str );

  return warlock_pet_t::create_action( name, options_str );
}

void grimoire_imp_lord_t::arise()
{
  // Grimoire: Imp Lord is summoned at a random position around the warlock (3 to 8 yards)
  current.distance = random_spawn_distance( target, o()->talents.grimoire_imp_lord->effectN( 2 ).radius() );

  warlock_pet_t::arise();

  // NOTE: 2026-12-12 Singe Magic on summon appears to interrupt the initial Greater Felbolt cast, delaying its restart
  greater_felbolt_cd->start( rng().gauss<300, 350>() );

  buffs.grimoire_of_service->trigger();

  o()->buffs.grimoire_imp_lord->trigger();
}

void grimoire_imp_lord_t::demise()
{
  if ( !current.sleeping )
  {
    buffs.grimoire_of_service->decrement();

    o()->buffs.grimoire_imp_lord->decrement();
  }

  warlock_pet_t::demise();
}

double grimoire_imp_lord_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  m *= 1.0 + buffs.grimoire_of_service->check_value();

  return m;
}

/// Grimoire: Imp Lord End

/// Grimoire: Fel Ravager Begin

struct abyssal_bite_t : public warlock_pet_spell_t
{
  abyssal_bite_t( warlock_pet_t* p, util::string_view options_str )
    : warlock_pet_spell_t( "Abyssal Bite", p, p->find_spell( 1277117 ) )
  { parse_options( options_str ); }

};

grimoire_fel_ravager_t::grimoire_fel_ravager_t( warlock_t* owner )
  : warlock_pet_t( owner, "grimoire_fel_ravager", PET_SERVICE_FELHUNTER ),
    max_energy_threshold( 167 ) // Empirical in-game value: usable at 160 energy, but the pet reacts with certain delay
{
  npc_id = owner->talents.grimoire_fel_ravager->effectN( 2 ).misc_value1();
  npc_suffix = "grimoire";

  // Grimoire: Fel Ravager is summoned 5 yards behind the warlock, to the left
  set_diagonal_spawn( -owner->talents.grimoire_fel_ravager->effectN( 2 ).radius() );

  // NOTE: 2026-07-11 Grimoire: Fel Ravager does not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;
  // NOTE: 2026-12-12 Grimoire: Fel Ravager does not count toward Sacrificed Souls (bug?)
  pet_triggers.sacrificed_souls &= !bugs;

  action_list_str = "travel/abyssal_bite,if=energy>=" + util::to_string( max_energy_threshold );

  abyssal_bite_cd = get_cooldown( "abyssal_bite" );
}

void grimoire_fel_ravager_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  resources.base[ RESOURCE_ENERGY ] = 200;
  resources.base_regen_per_second[ RESOURCE_ENERGY ] = 10;

  // 2026-08-26: Validated coefficients
  owner_coeff.ap_from_sp = 1.2555;
  owner_coeff.sp_from_sp = 2.51;
  owner_coeff.health = 0.5;

  melee_attack = new warlock_pet_melee_t( this );
  special_action = new base::spell_lock_t( this, "" );
}

action_t* grimoire_fel_ravager_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "abyssal_bite" )
    return new abyssal_bite_t( this, options_str );

  return warlock_pet_t::create_action( name, options_str );
}

void grimoire_fel_ravager_t::arise()
{
  // Grimoire: Fel Ravager summoned within melee range attacks and uses
  // Abyssal Bite immediately, otherwise it first needs to move to the target
  melee_on_summon = spawn_distance( target ) <= 5.0;
  if ( !melee_on_summon )
    melee_attack->reset();

  warlock_pet_t::arise();

  // Already in melee range, so no travel is needed before the first attack
  if ( melee_on_summon )
    current.distance = 1.0;

  // Grimoire: Fel Ravager casts Devour Magic on summon, spending its energy cost
  resource_loss( RESOURCE_ENERGY, find_spell( 19505 )->cost( POWER_ENERGY ) );

  if ( !melee_on_summon )
  {
    // The first auto attack is scheduled here so that it uses the haste inherited from the owner on summon
    debug_cast<warlock_pet_melee_t*>( melee_attack )->first = false;
    melee_attack->schedule_execute();
    // The first Abyssal Bite is delayed after summoning
    abyssal_bite_cd->start( rng().gauss<1120, 310>() );
  }

  buffs.grimoire_of_service->trigger();

  o()->buffs.grimoire_fel_ravager->trigger();
}

void grimoire_fel_ravager_t::demise()
{
  if ( !current.sleeping )
  {
    buffs.grimoire_of_service->decrement();

    o()->buffs.grimoire_fel_ravager->decrement();
  }

  warlock_pet_t::demise();
}

double grimoire_fel_ravager_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  m *= 1.0 + buffs.grimoire_of_service->check_value();

  return m;
}

/// Grimoire: Fel Ravager End

/// Dominion of Argus Pet Base begin
struct dominion_of_argus_spell_base_t : public warlock_pet_spell_t
{
  dominion_of_argus_spell_base_t( std::string_view name, dominion_of_argus_pet_t* p, const spell_data_t* data )
    : warlock_pet_spell_t( name, p, data )
  {
    background = repeating = false;
    // DoA pets have unhasted GCD
    gcd_type = gcd_haste_type::NONE;
  }
};

dominion_of_argus_pet_t::dominion_of_argus_pet_t( warlock_t* owner, std::string_view n, pet_e type )
  : warlock_pet_t( owner, n, type, true ), main_action( nullptr ), gcd_ai_delay( false ), gcd_wait_event( nullptr )
{
  resource_regeneration = regen_type::DISABLED;

  // 2026-08-26: Validated coefficients
  owner_coeff.sp_from_sp = 1.0;
  owner_coeff.health = 0.75;

  pet_affected_by.demonic_brutality = false;
  is_implosion_candidate = false;
  // NOTE: 2026-07-11 DoA guardians do not trigger Hellbent Commander on arise/demise (must wait to player heartbeat) (bug?)
  pet_triggers.hellbent_commander_arise &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;
  // NOTE: 2026-12-12 DoA guardians do not count toward Sacrificed Souls (bug?)
  pet_triggers.sacrificed_souls &= !bugs;
}

void dominion_of_argus_pet_t::set_main_action( action_t* a )
{
  this->main_action = a;
}

void dominion_of_argus_pet_t::create_buffs()
{
  warlock_pet_t::create_buffs();

  // Resume casting once a stun ends
  player_t::buffs.stunned->add_stack_change_callback( [ this ]( buff_t*, int, int cur ) {
    if ( cur == 0 )
      reschedule_main_action();
  } );
}

// Use APL-less logic to schedule the action executes since they only cast one spell.
// This significantly speeds up sim time when the pet is active, since we don't have to evaluate the APL every GCD.
void dominion_of_argus_pet_t::reschedule_main_action()
{
  if ( executing || channeling || gcd_wait_event || is_sleeping() || player_t::buffs.movement->check() || player_t::buffs.stunned->check() )
    return;

  timespan_t gcd_adjust = gcd_ready - sim->current_time();
  if ( gcd_adjust > 0_ms )
  {
    gcd_wait_event = make_event( sim, gcd_adjust + gcd_reaction_delay(), [ this ]() {
      gcd_wait_event = nullptr;
      reschedule_main_action();
    } );
  }
  else
  {
    main_action->set_target( o()->target );
    main_action->schedule_execute();
  }
}

timespan_t dominion_of_argus_pet_t::gcd_reaction_delay()
{
  // NOTE: 2026-12-12 After waiting for the GCD, some DoA pets react on ~0.4s AI ticks, modeled as a shifted exponential
  return gcd_ai_delay ? 50_ms + rng().exponential( 280_ms ) : 0_ms;
}

resource_e dominion_of_argus_pet_t::primary_resource() const
{
  return RESOURCE_NONE;
}

void dominion_of_argus_pet_t::schedule_ready( timespan_t /* delta_time */, bool /* waiting */ )
{
  // Clear the finished foreground action, as player_t::schedule_ready() would do
  if ( executing && !executing->execute_event )
    executing = nullptr;

  reschedule_main_action();
}

void dominion_of_argus_pet_t::acquire_target( retarget_source event, player_t* context )
{
  warlock_pet_t::acquire_target( event, context );
  // Resume casting if the previous attempt found no valid target (on arise, the pet stats are not updated yet)
  if ( event != retarget_source::SELF_ARISE )
    reschedule_main_action();
}

void dominion_of_argus_pet_t::finish_moving()
{
  warlock_pet_t::finish_moving();

  reschedule_main_action();
}

void dominion_of_argus_pet_t::arise()
{
  warlock_pet_t::arise();

  // Start casting their main action
  reschedule_main_action();
}

void dominion_of_argus_pet_t::demise()
{
  event_t::cancel( gcd_wait_event );

  warlock_pet_t::demise();
}
/// Dominion of Argus Pet Base end

/// Lady Sacrolash Begin
struct shadow_nova_t : public dominion_of_argus_spell_base_t
{
  shadow_nova_t( dominion_of_argus_pet_t* p )
    : dominion_of_argus_spell_base_t( "Shadow Nova", p, p->find_spell( 1282507 ) )
  {
    aoe                 = -1;
    reduced_aoe_targets = as<int>( data().effectN( 2 ).base_value() );
    // NOTE: 2026-12-09 One target takes unreduced damage (observed at 20 targets)
    full_amount_targets = 1;
  }
};

lady_sacrolash_t::lady_sacrolash_t( warlock_t* owner )
  : dominion_of_argus_pet_t( owner, "lady_sacrolash", PET_LADY_SACROLASH )
{
  npc_id = owner->talents.doa_lady_sacrolash_summon->effectN( 1 ).misc_value1();
  gcd_ai_delay = true;
}

void lady_sacrolash_t::arise()
{
  // DoA Lady Sacrolash is summoned at a random position around the warlock (3 to 8 yards)
  current.distance = random_spawn_distance( target, o()->talents.doa_lady_sacrolash_summon->effectN( 1 ).radius() );

  dominion_of_argus_pet_t::arise();
}

void lady_sacrolash_t::create_actions()
{
  dominion_of_argus_pet_t::create_actions();
  set_main_action( new shadow_nova_t( this ) );
}
/// Lady Sacrolash End

/// Grand Warlock Alythess Begin
struct blaze_t : public warlock_pet_spell_t
{
  blaze_t( dominion_of_argus_pet_t* p )
    : warlock_pet_spell_t( "Blaze", p, p->find_spell( 1282534 ) )
  {
    aoe = -1;
    background = dual = true;
    // NOTE: 2026-12-09 Despite its effect #2 (8), Blaze does not deal reduced damage beyond 8 targets (bug?)
    if ( !p->bugs )
      reduced_aoe_targets = as<int>( data().effectN( 2 ).base_value() );
  }
};

struct blaze_missile_t : public dominion_of_argus_spell_base_t
{
  blaze_missile_t( dominion_of_argus_pet_t* p )
    : dominion_of_argus_spell_base_t( "Blaze Missile", p, p->find_spell( 1282533 ) )
  {
    // Grand Warlock Alythess casts Blaze every 2.0s regardless of haste or distance, modeled as an unhasted 2s GCD
    trigger_gcd = 2_s;

    impact_action = new blaze_t( p );
    // Merge the two actions in the HTML report for cleaner reporting
    impact_action->stats = stats;
    stats->action_list.push_back( impact_action );
    name_str_reporting = "blaze";
  }

  void impact( action_state_t* s ) override
  {
    // NOTE: 2026-12-12 Blaze deals no damage if Grand Warlock Alythess has despawned when the missile lands (bug?)
    if ( p()->o()->bugs && !p()->is_source_spawn_alive( s ) )
      return;

    dominion_of_argus_spell_base_t::impact( s );
  }
};

grand_warlock_alythess_t::grand_warlock_alythess_t( warlock_t* owner )
  : dominion_of_argus_pet_t( owner, "grand_warlock_alythess", PET_GRAND_WARLOCK_ALYTHESS )
{
  npc_id = owner->talents.doa_grand_warlock_alythess_summon->effectN( 1 ).misc_value1();
}

void grand_warlock_alythess_t::arise()
{
  // DoA Grand Warlock Alythess is summoned at a random position around the warlock (3 to 8 yards)
  current.distance = random_spawn_distance( target, o()->talents.doa_grand_warlock_alythess_summon->effectN( 1 ).radius() );

  dominion_of_argus_pet_t::arise();
}

void grand_warlock_alythess_t::create_actions()
{
  dominion_of_argus_pet_t::create_actions();
  set_main_action( new blaze_missile_t( this ) );
}
/// Grand Warlock Alythess End

/// Antoran Inquisitor Begin
struct mind_sear_t : public warlock_pet_spell_t
{
  mind_sear_t( dominion_of_argus_pet_t* p )
    : warlock_pet_spell_t( "Mind Sear", p, p->find_spell( 1280460 ) )
  {
    background = true;
    aoe = -1;
  }
};

struct mind_sear_channel_t : public dominion_of_argus_spell_base_t
{
  mind_sear_channel_t( dominion_of_argus_pet_t* p )
    : dominion_of_argus_spell_base_t( "Mind Sear Channel", p, p->find_spell( 1280457 ) )
  {
    tick_action  = new mind_sear_t( p );
    hasted_ticks = false;
    tick_zero    = false;
    channeled    = true;
    base_tick_time     = data().effectN( 1 ).period();
    dot_duration       = data().duration();
    // NOTE: 2026-12-12 Antoran Inquisitor waits ~1s before starting each channel (also on summon), not affected by haste
    base_execute_time  = 1_s;
    name_str_reporting = "mind_sear";
  }

  double execute_time_pct_multiplier() const override
  { return 1.0; }

  void tick( dot_t* d ) override
  {
    // NOTE: 2026-12-12 The last tick coincides with the end of the channel and it is lost in-game
    if ( d->remains() > 0_ms )
      dominion_of_argus_spell_base_t::tick( d );
  }

  void last_tick( dot_t* d ) override
  {
    dominion_of_argus_spell_base_t::last_tick( d );

    debug_cast<dominion_of_argus_pet_t*>( player )->reschedule_main_action();
  }
};

antoran_inquisitor_t::antoran_inquisitor_t( warlock_t* owner )
  : dominion_of_argus_pet_t( owner, "antoran_inquisitor", PET_ANTORAN_INQUISITOR )
{
  npc_id = owner->talents.doa_antoran_inquisitor_summon->effectN( 1 ).misc_value1();
}

void antoran_inquisitor_t::arise()
{
  // DoA Antoran Inquisitor is summoned at a random position around the warlock (3 to 8 yards)
  current.distance = random_spawn_distance( target, o()->talents.doa_antoran_inquisitor_summon->effectN( 1 ).radius() );

  dominion_of_argus_pet_t::arise();
}

void antoran_inquisitor_t::create_actions()
{
  dominion_of_argus_pet_t::create_actions();
  set_main_action( new mind_sear_channel_t( this ) );
}
/// Antoran Inquisitor End

/// Antoran Jailer Begin
struct soul_barrage_t : public warlock_pet_spell_t
{
  soul_barrage_t( dominion_of_argus_pet_t* p ) : warlock_pet_spell_t( "Soul Barrage", p, p->find_spell( 1292391 ) )
  {
    background = dual = true;
  }
};

struct soul_barrage_cast_t : public dominion_of_argus_spell_base_t
{
  soul_barrage_cast_t( dominion_of_argus_pet_t* p )
    : dominion_of_argus_spell_base_t( "Soul Barrage (Cast)", p, p->find_spell( 1292384 ) )
  {
    aoe           = as<int>( data().effectN( 1 ).base_value() );
    radius        = data().effectN( 1 ).radius();
    impact_action = new soul_barrage_t( p );

    // Merge the two actions in the HTML report for cleaner reporting
    impact_action->stats = stats;
    stats->action_list.push_back( impact_action );
    name_str_reporting = "soul_barrage";
  }

  void execute() override
  {
    dominion_of_argus_spell_base_t::execute();

    // NOTE: 2026-12-12 Antoran Jailer cannot start a new cast until ~0.3s after the previous one finishes
    player->gcd_ready = std::max( player->gcd_ready, sim->current_time() + 300_ms );
  }
};

antoran_jailer_t::antoran_jailer_t( warlock_t* owner )
  : dominion_of_argus_pet_t( owner, "antoran_jailer", PET_ANTORAN_JAILER )
{
  npc_id = owner->talents.doa_antoran_jailer_summon->effectN( 1 ).misc_value1();
  gcd_ai_delay = true;
}

void antoran_jailer_t::arise()
{
  // DoA Antoran Jailer is summoned at a random position around the warlock (3 to 8 yards)
  current.distance = random_spawn_distance( target, o()->talents.doa_antoran_jailer_summon->effectN( 1 ).radius() );

  dominion_of_argus_pet_t::arise();
}

void antoran_jailer_t::create_actions()
{
  dominion_of_argus_pet_t::create_actions();
  set_main_action( new soul_barrage_cast_t( this ) );
}

/// Antoran Jailer End

}  // namespace demonology

namespace destruction
{

/// Infernal Begin

infernal_t::infernal_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_INFERNAL, true ), immolation( nullptr )
{
  npc_id = owner->talents.summon_infernal_main->effectN( 1 ).misc_value1();

  resource_regeneration = regen_type::DISABLED;

  type = MAIN;

  owner_coeff.ap_from_sp = 2.2275;
  owner_coeff.sp_from_sp = 2.2275;
}

struct immolation_tick_t : public warlock_pet_spell_t
{
  immolation_tick_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Immolation", p, p->o()->talents.immolation_dmg )
  {
    aoe = -1;
    background = may_crit = true;
  }
};

struct infernal_melee_t : warlock_pet_melee_t
{
  infernal_melee_t( warlock_pet_t* p, double wm, const char* name = "melee" ) :
    warlock_pet_melee_t ( p, wm, name )
  { }
};

void infernal_t::init_base_stats()
{
  warlock_pet_t::init_base_stats();

  melee_attack = new infernal_melee_t( this, 1.0 );
}

void infernal_t::create_buffs()
{
  warlock_pet_t::create_buffs();

  auto damage = new immolation_tick_t( this );

  immolation = make_buff<buff_t>( this, "immolation", o()->talents.immolation_buff )
                   ->set_tick_behavior( buff_tick_behavior::REFRESH )
                   ->set_tick_callback( [ damage, this ]( buff_t*, int, timespan_t ) {
                     // Immolation only deals damage once the Infernal is within its radius of the target
                     if ( target && current.distance <= ( damage->radius + target->combat_reach ) )
                       damage->execute_on_target( target );
                   } );
}

void infernal_t::arise()
{
  // Infernals are summoned at the target location
  current.distance = 1.0;

  warlock_pet_t::arise();

  // 2024-07-18 Testing indicates there is a delay after spawn before first melee
  // Embers looks to trigger at around the same time as first melee swing, but Immolation takes longer to apply (and has no zero-tick)
  // Additionally, there is some unknown amount of movement adjustment the pet can take, so we model this with a distribution
  timespan_t delay = rng().gauss<1000, 100>();

  make_event( *sim, delay, [ this ] {
    buffs.embers->trigger();

    melee_attack->set_target( target );
    melee_attack->schedule_execute();
  } );

  timespan_t immolation_delay = rng().range( 0_ms, 750_ms );
  make_event( *sim, delay + immolation_delay, [ this ] {
    immolation->trigger();
  } );
}

void infernal_t::demise()
{
  warlock_pet_t::demise();

  if ( o()->hero.abyssal_dominion.ok() && type == MAIN )
    make_event( sim, [ this ] {
      // Summon two infernal fragments
      o()->summons.fragment->execute();
      o()->summons.fragment->execute();
    } );
}

double infernal_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  if ( o()->hero.abyssal_dominion.ok() && ( type == MAIN || type == RAIN ) )
    m *= 1.0 + o()->hero.abyssal_dominion->effectN( 3 ).percent();

  return m;
}

/// Infernal End

/// Infernal Rain of Chaos Begin

infernal_roc_t::infernal_roc_t( warlock_t* owner, util::string_view name ) : destruction::infernal_t( owner, name )
{
  npc_id = owner->talents.summon_infernal_roc->effectN( 1 ).misc_value1();
  npc_suffix = "roc";

  type                   = RAIN;
  owner_coeff.ap_from_sp = 1.5;
  owner_coeff.sp_from_sp = 1.5;
}

/// Infernal Rain of Chaos End
///
/// Dimensional Rifts Begin

shadowy_tear_t::shadowy_tear_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
{
  npc_id = owner->talents.shadowy_tear_summon->effectN( 1 ).misc_value1();

  resource_regeneration = regen_type::DISABLED;

  action_list_str = "shadow_barrage";
}

struct rift_shadow_bolt_t : public warlock_pet_spell_t
{
  rift_shadow_bolt_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Shadow Bolt", p, p->o()->talents.rift_shadow_bolt )
  {
      background = dual = true;
  }
};

struct shadow_barrage_t : public warlock_pet_spell_t
{
  shadow_barrage_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Shadow Barrage", p, p->o()->talents.shadow_barrage )
  {
    tick_action = new rift_shadow_bolt_t( p );
  }

  bool ready() override
  {
    if ( debug_cast<shadowy_tear_t*>( p() )->barrages <=0 )
      return false;

    return warlock_pet_spell_t::ready();
  }

  void execute() override
  {
    warlock_pet_spell_t::execute();

    debug_cast<shadowy_tear_t*>( p() )->barrages--;
  }

  double last_tick_factor( const dot_t*, timespan_t, timespan_t ) const override
  { return 1.0; }
};

void shadowy_tear_t::arise()
{
  // Shadowy Tear is summoned at a random position around the warlock, 3 to 10 yards
  current.distance = random_spawn_distance( target, o()->talents.shadowy_tear_summon->effectN( 1 ).radius() );

  warlock_pet_t::arise();

  barrages = 1;
}

action_t* shadowy_tear_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "shadow_barrage" )
    return new shadow_barrage_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

unstable_tear_t::unstable_tear_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
{
  npc_id = owner->talents.unstable_tear_summon->effectN( 1 ).misc_value1();

  resource_regeneration = regen_type::DISABLED;

  action_list_str = "chaos_barrage";
}

struct chaos_barrage_tick_t : public warlock_pet_spell_t
{
  chaos_barrage_tick_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Chaos Barrage (tick)", p, p->o()->talents.chaos_barrage_tick )
  {
      background = dual = true;
  }
};

struct chaos_barrage_t : public warlock_pet_spell_t
{
  chaos_barrage_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Chaos Barrage", p, p->o()->talents.chaos_barrage )
  {
    tick_action = new chaos_barrage_tick_t( p );
  }

  bool ready() override
  {
    if ( debug_cast<unstable_tear_t*>( p() )->barrages <= 0 )
      return false;

    return warlock_pet_spell_t::ready();
  }

  void execute() override
  {
    warlock_pet_spell_t::execute();

    debug_cast<unstable_tear_t*>( p() )->barrages--;
  }
};

void unstable_tear_t::arise()
{
  // Unstable Tear is summoned 8 yards directly behind the warlock
  current.distance = o()->get_player_distance( *target ) + o()->talents.unstable_tear_summon->effectN( 1 ).radius();

  // NOTE: 2026-12-12 Unstable Tear waits ~1.5 seconds after being summoned before casting Chaos Barrage
  gcd_ready = sim->current_time() + 1500_ms;

  warlock_pet_t::arise();

  barrages = 1;
}

action_t* unstable_tear_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "chaos_barrage" )
    return new chaos_barrage_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

chaos_tear_t::chaos_tear_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
{
  npc_id = owner->talents.chaos_tear_summon->effectN( 1 ).misc_value1();

  resource_regeneration = regen_type::DISABLED;

  action_list_str = "chaos_bolt";
}

struct rift_chaos_bolt_t : public warlock_pet_spell_t
{
  rift_chaos_bolt_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Chaos Bolt", p, p->o()->talents.rift_chaos_bolt )
  { }

  double composite_crit_chance() const override
  { return 1.0; }

  bool ready() override
  {
    if ( debug_cast<chaos_tear_t*>( p() )->bolts <= 0 )
      return false;

    return warlock_pet_spell_t::ready();
  }

  void execute() override
  {
    warlock_pet_spell_t::execute();

    debug_cast<chaos_tear_t*>( p() )->bolts--;
  }

  double composite_da_multiplier( const action_state_t* s ) const override
  {
    double m = warlock_pet_spell_t::composite_da_multiplier( s );

    m *= 1.0 + p()->current_pet_stats.composite_spell_crit;

    return m;
  }

  double action_multiplier() const override
  {
    double m = warlock_pet_spell_t::action_multiplier();

    double min_percentage = p()->o()->talents.chaos_incarnate.ok() ? p()->o()->talents.chaos_incarnate->effectN( 1 ).percent() : 0.5;
    double chaotic_energies_rng = rng().range( min_percentage , 1.0 );

    if ( p()->o()->normalize_destruction_mastery )
      chaotic_energies_rng = ( min_percentage + 1.0 ) * 0.5;

    m *= 1.0 + chaotic_energies_rng * p()->o()->cache.mastery_value();

    return m;
  }
};

void chaos_tear_t::arise()
{
  // Chaos Tear is summoned at a random position around the warlock, 3 to 10 yards
  current.distance = random_spawn_distance( target, o()->talents.chaos_tear_summon->effectN( 1 ).radius() );

  // NOTE: 2026-12-12 Chaos Tear waits ~1.5 seconds after being summoned before casting Chaos Bolt
  gcd_ready = sim->current_time() + 1500_ms;

  warlock_pet_t::arise();

  bolts = 1;
}

action_t* chaos_tear_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "chaos_bolt" )
    return new rift_chaos_bolt_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

/// Dimensional Rifts End

/// Overfiend Begin

overfiend_t::overfiend_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
{
  npc_id = owner->talents.summon_overfiend->effectN( 1 ).misc_value1();

  // Overfiend is summoned 5 yards behind the warlock, to the left
  set_diagonal_spawn( -owner->talents.summon_overfiend->effectN( 1 ).radius() );

  resource_regeneration = regen_type::DISABLED;

  action_list_str = "chaos_bolt";
}

struct overfiend_chaos_bolt_t : public warlock_pet_spell_t
{
  overfiend_chaos_bolt_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Chaos Bolt", p, p->o()->talents.overfiend_cb )
  {
    spell_power_mod.direct = p->o()->talents.chaos_bolt->effectN( 1 ).sp_coeff();

    base_dd_multiplier *= p->o()->talents.avatar_of_destruction->effectN( 1 ).percent();
  }

  double composite_crit_chance() const override
  { return 1.0; }

  double composite_da_multiplier( const action_state_t* s ) const override
  {
    double m = warlock_pet_spell_t::composite_da_multiplier( s );

    m *= 1.0 + p()->current_pet_stats.composite_spell_crit;

    return m;
  }

  double action_multiplier() const override
  {
    double m = warlock_pet_spell_t::action_multiplier();

    double min_percentage = p()->o()->talents.chaos_incarnate.ok() ? p()->o()->talents.chaos_incarnate->effectN( 1 ).percent() : 0.5;
    double chaotic_energies_rng = rng().range( min_percentage , 1.0 );

    if ( p()->o()->normalize_destruction_mastery )
      chaotic_energies_rng = ( min_percentage + 1.0 ) * 0.5;

    m *= 1.0 + chaotic_energies_rng * p()->o()->cache.mastery_value();

    return m;
  }
};

action_t* overfiend_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "chaos_bolt" )
    return new overfiend_chaos_bolt_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

/// Overfiend End

}  // namespace destruction

namespace affliction
{

/// Darkglare Begin

darkglare_t::darkglare_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_DARKGLARE, true )
{
  npc_id = owner->talents.darkglare_summon->effectN( 1 ).misc_value1();

  action_list_str += "eye_beam";
}

struct eye_beam_t : public warlock_pet_spell_t
{
  player_t* last_chain_target = nullptr;

  eye_beam_t( warlock_pet_t* p ) : warlock_pet_spell_t( "Eye Beam", p, p->o()->talents.eye_beam )
  {
    if ( sim->dbc->wowv() < wowv_t( 12, 2, 0 ) )
    {
      if ( p->o()->talents.nether_plating.ok() )
        radius = p->o()->talents.nether_plating->effectN( 2 ).base_value();
    }
  }

  double composite_target_multiplier( player_t* target ) const override
  {
    double m = warlock_pet_spell_t::composite_target_multiplier( target );

    double dot_multiplier = p()->o()->talents.darkglare_summon->effectN( 3 ).percent();
    if ( sim->dbc->wowv() < wowv_t( 12, 2, 0 ) )
    {
      // NOTE: 2026-02-17 Darkglare Eye Beam target multipliers when using Nether Plating
      // Expected behavior: Each target hit in AoE takes damage based on their DoT count
      // Ingame real behavior (bug?): Only the last target hit in the AoE chain receives increased damage,
      // and it does so based on the DoT count of the first target hit (the target of the Darkglare).
      if ( !p()->o()->bugs || !p()->o()->talents.nether_plating.ok() )
      {
        // NOTE: 2026-12-09 Seed of Corruption does not count toward the damage per dot bonus for Darkglare Eye Beam (bug?)
        double dots = p()->o()->get_target_data( target )->count_affliction_dots( p()->bugs );

        m *= 1.0 + ( dots * dot_multiplier );
      }
      else
      {
        assert( last_chain_target && "Darkglare has no valid AoE last chain target" );
        if ( target == last_chain_target )
        {
          // NOTE: 2026-12-09 Seed of Corruption does not count toward the damage per dot bonus for Darkglare Eye Beam (bug?)
          double dots = p()->o()->get_target_data( p()->target )->count_affliction_dots( p()->bugs );

          m *= 1.0 + ( dots * dot_multiplier );
        }
      }
    }
    else
    {
      // NOTE: 2026-12-09 Seed of Corruption does not count toward the damage per dot bonus for Darkglare Eye Beam (bug?)
      double dots = p()->o()->get_target_data( target )->count_affliction_dots( p()->bugs );

      m *= 1.0 + ( dots * dot_multiplier );
    }

    return m;
  }

  void execute() override
  {
    if ( sim->dbc->wowv() < wowv_t( 12, 2, 0 ) )
    {
      int num_targets = n_targets();
      if ( p()->o()->bugs && p()->o()->talents.nether_plating.ok() && ( num_targets == -1 || num_targets > 0 ) )
      {
        std::vector<player_t*>& tl = target_list();
        const int max_targets = as<int>( tl.size() );
        num_targets = ( num_targets < 0 ) ? max_targets : std::min( max_targets, num_targets );
        last_chain_target = ( num_targets > 0 ) ? tl[ num_targets - 1 ] : nullptr;
      }
    }

    warlock_pet_spell_t::execute();
  }
};

void darkglare_t::arise()
{
  warlock_pet_t::arise();

  o()->buffs.darkglare_presence->trigger();
};

void darkglare_t::demise()
{
  if ( !current.sleeping )
  {
    if ( sim->dbc->wowv() >= wowv_t( 12, 2, 0 ) )
    {
      buffs.summoning_sickness->expire();

      if ( o()->talents.malefic_grasp.ok() )
        o()->buffs.malefic_grasp_override->trigger( as<int>( o()->talents.malefic_grasp->effectN( 1 ).base_value() ) );

      // NOTE: 2026-12-08 Darkglare Presence expires when one darkglare despawns, even if any other darkglare is still present (bug)
      if ( o()->bugs )
      {
        o()->buffs.darkglare_presence->expire();
      }
      else
      {
        if ( o()->warlock_pet_list.darkglares.n_active_pets() <= 1 )
          o()->buffs.darkglare_presence->expire();
      }
    }
    else
    {
      o()->buffs.darkglare_presence->expire();
    }
  }

  warlock_pet_t::demise();
};

action_t* darkglare_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "eye_beam" )
    return new eye_beam_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

double darkglare_t::composite_player_multiplier( school_e school ) const
{
  double m = warlock_pet_t::composite_player_multiplier( school );

  if ( sim->dbc->wowv() >= wowv_t( 12, 2, 0 ) )
  {
    m *= 1.0 + buffs.summoning_sickness->check_value();
  }

  return m;
}

/// Darkglare End

/// Desperate Soul Begin

desperate_soul_t::desperate_soul_t( warlock_t* owner, util::string_view name )
  : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
{
  npc_id = owner->talents.summon_desperate_soul->effectN( 1 ).misc_value1();

  action_list_str = "wrath_of_nathreza";
}

struct wrath_of_nathreza_t : public warlock_pet_spell_t
{
  wrath_of_nathreza_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Wrath of Nathreza", p, p->o()->talents.wrath_of_nathreza_impact )
  {
    background = dual = true;
    aoe = -1;
    reduced_aoe_targets = as<int>( p->o()->talents.wrath_of_nathreza->effectN( 2 ).base_value() );
    // NOTE: 2026-12-09 One target takes unreduced damage (observed at 20 targets)
    full_amount_targets = 1;
  }
};

struct wrath_of_nathreza_cast_t : public warlock_pet_spell_t
{
  wrath_of_nathreza_cast_t( warlock_pet_t* p )
    : warlock_pet_spell_t( "Wrath of Nathreza (Cast)", p, p->o()->talents.wrath_of_nathreza )
  {
    impact_action = new wrath_of_nathreza_t( p );

    // Merge the two actions in the HTML report for cleaner reporting
    impact_action->stats = stats;
    stats->action_list.push_back( impact_action );
    name_str_reporting = "wrath_of_nathreza";
  }

  bool ready() override
  {
    if ( debug_cast<desperate_soul_t*>( p() )->wraths <= 0 )
      return false;

    return warlock_pet_spell_t::ready();
  }

  void execute() override
  {
    if ( p()->o()->haunt_target && !p()->o()->haunt_target->is_sleeping() )
      set_target( p()->o()->haunt_target );

    warlock_pet_spell_t::execute();

    debug_cast<desperate_soul_t*>( p() )->wraths--;

    if ( debug_cast<desperate_soul_t*>( p() )->wraths <= 0 )
      make_event( sim, 0_ms, [ this ]() { player->cast_pet()->dismiss(); } );
  }
};

void desperate_soul_t::arise()
{
  // Desperate Soul is summoned at a random position around the warlock (3 to 5 yards)
  current.distance = random_spawn_distance( target, o()->talents.summon_desperate_soul->effectN( 1 ).radius() );

  // NOTE: 2026-12-12 Desperate Soul waits 1 second (unhasted) before casting Wrath of Nathreza
  gcd_ready = sim->current_time() + 1_s;

  warlock_pet_t::arise();

  wraths = 1;
};

action_t* desperate_soul_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "wrath_of_nathreza" )
    return new wrath_of_nathreza_cast_t( this );

  return warlock_pet_t::create_action( name, options_str );
}

/// Desperate_Soul End

}  // namespace affliction

namespace diabolist
{
  /// Diabolic Ritual Demons Begin

  overlord_t::overlord_t( warlock_t* owner, util::string_view name )
    : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
  {
    npc_id = owner->hero.summon_overlord->effectN( 1 ).misc_value1();

    // Overlord is summoned 8 yards behind the warlock, to the left
    set_diagonal_spawn( -owner->hero.summon_overlord->effectN( 1 ).radius() );

    is_implosion_candidate = false;
    pet_affected_by.demonic_brutality = false;
    // NOTE: 2026-07-11 Diabolist guardians do not trigger Hellbent Commander (bug?)
    pet_triggers.hellbent_commander_heartbeat &= !bugs;
    pet_triggers.hellbent_commander_arise &= !bugs;
    pet_triggers.hellbent_commander_demise &= !bugs;
    // NOTE: 2026-12-12 Diabolist guardians do not count toward Sacrificed Souls (bug?)
    pet_triggers.sacrificed_souls &= !bugs;
    resource_regeneration = regen_type::DISABLED;

    owner_coeff.ap_from_sp = 1.0;

    action_list_str = "charge/wicked_cleave";
  }

  struct overlord_charge_t : warlock_pet_t::travel_t
  {
    overlord_charge_t( overlord_t* p ) : warlock_pet_t::travel_t( p, "charge" )
    {
      speed = 32.0;
    }

    bool ready() override
    {
      // Overlord will do the charge even if is summoned at melee range. In addition, the charge can only occur once.
      return debug_cast<overlord_t*>( player )->charge_executes > 0;
    }

    timespan_t execute_time() const override
    {
      const timespan_t cast_time = 1_s; // TODO: Set cast time from spell data (432113)
      return cast_time * player->cache.spell_cast_speed() + warlock_pet_t::travel_t::execute_time();
    }

    void execute() override
    {
      warlock_pet_t::travel_t::execute();

      debug_cast<overlord_t*>( player )->charge_executes--;
    }
  };

  struct wicked_cleave_t : public warlock_pet_spell_t
  {
    wicked_cleave_t( warlock_pet_t* p )
      : warlock_pet_spell_t( "Wicked Cleave", p, p->o()->hero.wicked_cleave )
    { aoe = -1; }

    bool ready() override
    {
      if ( debug_cast<overlord_t*>( p() )->cleaves <= 0 )
        return false;

      return warlock_pet_spell_t::ready();
    }

    void execute() override
    {
      warlock_pet_spell_t::execute();

      debug_cast<overlord_t*>( p() )->cleaves--;

      if ( debug_cast<overlord_t*>( p() )->cleaves <= 0 )
        make_event( sim, 0_ms, [ this ]() { player->cast_pet()->dismiss(); } );
    }

    // NOTE: 2026-02-17 Overlord Wicked Cleave crits does not benefit from other crit dmg bonus multipliers (bug?)
    double composite_crit_damage_bonus_multiplier() const override
    { return p()->bugs ? 1.0 : warlock_pet_spell_t::composite_crit_damage_bonus_multiplier(); }

    double composite_da_multiplier( const action_state_t* s ) const override
    {
      double m = warlock_pet_spell_t::composite_da_multiplier( s ); // base value

      if ( p()->o()->demonology() )
      {
        // Modify Diab Demons damage for Demonology
        m *= 1.0 + p()->o()->hero.diabolic_ritual->effectN( 3 ).percent();
      }

      if ( p()->o()->destruction() )
      {
        // Modify Diab Demons damage for Destruction
        m *= 1.0 + p()->o()->hero.diabolic_ritual->effectN( 4 ).percent();
      }

      return m;
    }

    void impact( action_state_t* s ) override
    {
      warlock_pet_spell_t::impact( s );

      if ( p()->o()->hero.cloven_souls.ok() )
        owner_td( s->target )->debuffs.cloven_soul->trigger();
    }
  };

  void overlord_t::arise()
  {
    warlock_pet_t::arise();

    charge_executes = 1;
    cleaves = 1;
  }

  action_t* overlord_t::create_action( util::string_view name, util::string_view options_str )
  {
    if ( name == "wicked_cleave" )
      return new wicked_cleave_t( this );
    if ( name == "charge" )
      return new overlord_charge_t( this );

    return warlock_pet_t::create_action( name, options_str );
  }

  // NOTE: 2026-02-17 Overlord does not benefit from critical dmg multiplier effects (bug?)
  double overlord_t::composite_player_critical_damage_multiplier( const action_state_t* s, school_e school ) const
  { return bugs ? 1.0 : warlock_pet_t::composite_player_critical_damage_multiplier( s, school ); }

  mother_of_chaos_t::mother_of_chaos_t( warlock_t* owner, util::string_view name )
    : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
  {
    npc_id = owner->hero.summon_mother->effectN( 1 ).misc_value1();

    // Mother of Chaos is summoned 8 yards behind the warlock, to the right
    set_diagonal_spawn( -owner->hero.summon_mother->effectN( 1 ).radius() );

    is_implosion_candidate = false;
    pet_affected_by.demonic_brutality = false;
    // NOTE: 2026-07-11 Diabolist guardians do not trigger Hellbent Commander (bug?)
    pet_triggers.hellbent_commander_heartbeat &= !bugs;
    pet_triggers.hellbent_commander_arise &= !bugs;
    pet_triggers.hellbent_commander_demise &= !bugs;
    // NOTE: 2026-12-12 Diabolist guardians do not count toward Sacrificed Souls (bug?)
    pet_triggers.sacrificed_souls &= !bugs;

    action_list_str = "chaos_salvo";
  }

  struct chaos_salvo_tick_t : public warlock_pet_spell_t
  {
    chaos_salvo_tick_t( warlock_pet_t* p )
      : warlock_pet_spell_t( "Chaos Salvo (tick)", p, p->o()->hero.chaos_salvo_dmg )
    {
      background = dual = true;
      aoe = -1;

      travel_speed = p->o()->hero.chaos_salvo_missile->missile_speed();
    }

    void impact( action_state_t* s ) override
    {
      // NOTE: 2026-12-12 Chaos Salvo missiles still in flight when Mother of Chaos despawns deal no damage (bug)
      if ( p()->o()->bugs && !p()->is_source_spawn_alive( s ) )
        return;

      warlock_pet_spell_t::impact( s );
    }

    double composite_da_multiplier( const action_state_t* s ) const override
    {
      double m = warlock_pet_spell_t::composite_da_multiplier( s ); // base value

      if ( p()->o()->demonology() )
      {
        // Modify Diab Demons damage for Demonology
        m *= 1.0 + p()->o()->hero.diabolic_ritual->effectN( 3 ).percent();
      }

      if ( p()->o()->destruction() )
      {
        // Modify Diab Demons damage for Destruction
        m *= 1.0 + p()->o()->hero.diabolic_ritual->effectN( 4 ).percent();
      }

      return m;
    }
  };

  struct chaos_salvo_t : public warlock_pet_spell_t
  {
    chaos_salvo_t( warlock_pet_t* p )
      : warlock_pet_spell_t( "Chaos Salvo", p, p->o()->hero.chaos_salvo )
    {
      channeled = true;
      // NOTE: 2026-12-12 Chaos Salvo tick period (0.2s) and channel duration (4s) scale linearly with haste,
      // verified in-game between ~17% and ~70% haste. No cap observed in that range (higher values not tested)
      hasted_dot_duration = true;
      // Model Chaos Salvo as a fixed-tick, haste-scaled channel, without energy limiting its duration
      base_costs_per_tick[ RESOURCE_ENERGY ] = 0.0;
      tick_action = new chaos_salvo_tick_t( p );
    }

    void tick( dot_t* d ) override
    {
      warlock_pet_spell_t::tick( d );

      // NOTE: 2026-12-12 Each Chaos Salvo tick launches two missiles in-game
      // Mirror action_t::tick() for the second missile so both share the same state, result type (tick damage) and proc type
      action_state_t* s = tick_action->get_state( tick_action->execute_state );
      s->target = d->target;
      tick_action->update_state( s, tick_action->amount_type( s, tick_action->direct_tick ) );
      tick_action->schedule_execute( s );
    }

    bool ready() override
    {
      if ( debug_cast<mother_of_chaos_t*>( p() )->salvos <= 0 )
        return false;

      return warlock_pet_spell_t::ready();
    }

    void execute() override
    {
      warlock_pet_spell_t::execute();

      debug_cast<mother_of_chaos_t*>( p() )->salvos--;
    }

    void last_tick( dot_t* d ) override
    {
      warlock_pet_spell_t::last_tick( d );

      if ( debug_cast<mother_of_chaos_t*>( p() )->salvos <= 0 )
      {
        // NOTE: 2026-12-12 Mother of Chaos despawns ~600ms after the last tick
        make_event( sim, 600_ms, [ this, spawn_index = player->actor_spawn_index ]() {
          if ( p()->is_spawn_alive( spawn_index ) )
            p()->dismiss();
        } );
      }
    }
  };

  void mother_of_chaos_t::arise()
  {
    warlock_pet_t::arise();

    salvos = 1;
  }

  action_t* mother_of_chaos_t::create_action( util::string_view name, util::string_view options_str )
  {
    if ( name == "chaos_salvo" )
      return new chaos_salvo_t( this );

    return warlock_pet_t::create_action( name, options_str );
  }

  pit_lord_t::pit_lord_t( warlock_t* owner, util::string_view name )
    : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
  {
    npc_id = owner->hero.summon_pit_lord->effectN( 1 ).misc_value1();

    // Pit Lord is summoned 8 yards behind the warlock, to the right
    set_diagonal_spawn( -owner->hero.summon_pit_lord->effectN( 1 ).radius() );

    is_implosion_candidate = false;
    pet_affected_by.demonic_brutality = false;
    // NOTE: 2026-07-11 Diabolist guardians do not trigger Hellbent Commander (bug?)
    pet_triggers.hellbent_commander_heartbeat &= !bugs;
    pet_triggers.hellbent_commander_arise &= !bugs;
    pet_triggers.hellbent_commander_demise &= !bugs;
    // NOTE: 2026-12-12 Diabolist guardians do not count toward Sacrificed Souls (bug?)
    pet_triggers.sacrificed_souls &= !bugs;
    resource_regeneration = regen_type::DISABLED;

    action_list_str = "felseeker";
  }

  struct felseeker_tick_t : public warlock_pet_spell_t
  {
    felseeker_tick_t( warlock_pet_t* p )
      : warlock_pet_spell_t( "Felseeker (tick)", p, p->o()->hero.felseeker_dmg )
    {
      background = dual = true;
      aoe = -1;

      base_costs[ RESOURCE_ENERGY ] = 0.0;
    }

    void update_state( action_state_t* s, unsigned flags, result_amount_type rt ) override
    {
      warlock_pet_spell_t::update_state( s, flags, rt );

      // NOTE: 2026-12-12 The last Felseeker tick loses Demonic Brutality's crit bonus (bug),
      // presumably because Pit Lord despawns when its energy runs out
      if ( p()->o()->bugs && p()->resources.current[ RESOURCE_ENERGY ] <= p()->o()->hero.felseeker_dmg->cost( POWER_ENERGY ) )
        debug_cast<warlock_pet_action_state_t*>( s )->source_spawn_index = -1;
    }

    double composite_da_multiplier( const action_state_t* s ) const override
    {
      double m = warlock_pet_spell_t::composite_da_multiplier( s ); // base value

      if ( p()->o()->demonology() )
      {
        // Modify Diab Demons damage for Demonology
        m *= 1.0 + p()->o()->hero.diabolic_ritual->effectN( 3 ).percent();
      }

      if ( p()->o()->destruction() )
      {
        // Modify Diab Demons damage for Destruction
        m *= 1.0 + p()->o()->hero.diabolic_ritual->effectN( 4 ).percent();
      }

      return m;
    }
  };

  struct felseeker_t : public warlock_pet_spell_t
  {
    felseeker_t( warlock_pet_t* p )
      : warlock_pet_spell_t( "Felseeker", p, p->o()->hero.felseeker )
    {
      channeled = true;
      // Felseeker ticks on cast completion and its channel duration scales with haste (4 ticks total)
      tick_zero = true;
      tick_on_application = false;
      hasted_dot_duration = true;
      tick_action = new felseeker_tick_t( p );
      // 25 energy is consumed on cast completion and 25 energy per tick, despawning Pit Lord at 0 energy
      resource_current = RESOURCE_ENERGY;
      base_costs[ RESOURCE_ENERGY ] = p->o()->hero.felseeker_dmg->cost( POWER_ENERGY );
      base_costs_per_tick[ RESOURCE_ENERGY ] = p->o()->hero.felseeker_dmg->cost( POWER_ENERGY );
    }

    bool ready() override
    {
      if ( debug_cast<pit_lord_t*>( p() )->felseekers <= 0 )
        return false;

      return warlock_pet_spell_t::ready();
    }

    void execute() override
    {
      warlock_pet_spell_t::execute();

      debug_cast<pit_lord_t*>( p() )->felseekers--;
    }

    void last_tick( dot_t* d ) override
    {
      warlock_pet_spell_t::last_tick( d );

      if ( debug_cast<pit_lord_t*>( p() )->felseekers <= 0 )
        make_event( sim, 0_ms, [ this ]() { player->cast_pet()->dismiss(); } );
    }
  };

  void pit_lord_t::arise()
  {
    warlock_pet_t::arise();

    felseekers = 1;
  }

  void pit_lord_t::init_base_stats()
  {
    warlock_pet_t::init_base_stats();

    resources.base[ RESOURCE_ENERGY ] = 100;
  }

  action_t* pit_lord_t::create_action( util::string_view name, util::string_view options_str )
  {
    if ( name == "felseeker" )
      return new felseeker_t( this );

    return warlock_pet_t::create_action( name, options_str );
  }

  /// Diabolic Ritual Demons End

  /// Infernal Fragment Begin

  infernal_fragment_t::infernal_fragment_t( warlock_t* owner, util::string_view name )
    : destruction::infernal_t( owner, name )
  {
    npc_id = owner->hero.infernal_fragmentation->effectN( 1 ).misc_value1();

    type = FRAG;
    owner_coeff.ap_from_sp = 1.5 * owner->hero.abyssal_dominion->effectN( 4 ).percent();
    owner_coeff.sp_from_sp = 1.5 * owner->hero.abyssal_dominion->effectN( 4 ).percent();
  }

  /// Infernal Fragment End

  /// Diabolic Imp Begin

  diabolic_imp_t::diabolic_imp_t( warlock_t* owner, util::string_view name )
    : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
  {
    npc_id = owner->hero.diabolic_imp->effectN( 1 ).misc_value1();

    // Diabolic Imp is summoned 3 yards in front of the warlock, to the left (the radius is not in spell data)
    set_diagonal_spawn( 3.0 );

    resource_regeneration = regen_type::DISABLED;

    action_list_str = "diabolic_bolt";
  }

  struct diabolic_bolt_t : public warlock_pet_spell_t
  {
    diabolic_bolt_t( warlock_pet_t* p )
      : warlock_pet_spell_t( "Diabolic Bolt", p, p->o()->hero.diabolic_bolt )
    { base_costs[ RESOURCE_ENERGY ] = 0.0; }

    bool ready() override
    {
      if ( debug_cast<diabolic_imp_t*>( p() )->bolts <= 0 )
        return false;

      return warlock_pet_spell_t::ready();
    }

    void execute() override
    {
      warlock_pet_spell_t::execute();

      debug_cast<diabolic_imp_t*>( p() )->bolts--;

      if ( debug_cast<diabolic_imp_t*>( p() )->bolts <= 0 )
        make_event( sim, 0_ms, [ this ]() { player->cast_pet()->dismiss(); } );
    }
  };

  void diabolic_imp_t::arise()
  {
    warlock_pet_t::arise();

    bolts = 5;
  }

  action_t* diabolic_imp_t::create_action( util::string_view name, util::string_view options_str )
  {
    if ( name == "diabolic_bolt" )
      return new diabolic_bolt_t( this );

    return warlock_pet_t::create_action( name, options_str );
  }

  /// Diabolic Imp End
}  // namespace diabolist

namespace soul_harvester
{
/// Rampaging Demonic Soul Begin
struct soul_swipe_base_t : public warlock_pet_spell_t
{
  soul_swipe_base_t( std::string_view n, warlock_pet_t* p, const spell_data_t* s ) : warlock_pet_spell_t( n, p, s )
  {
    base_dd_multiplier *= 1.0 + p->o()->hero.eternal_hunger->effectN( 2 ).percent();
  }
};

struct soul_swipe_aoe_t : public soul_swipe_base_t
{
  soul_swipe_aoe_t( warlock_pet_t* p, std::string_view n = "soul_swipe_aoe" )
    : soul_swipe_base_t( n, p, p->find_spell( 1269049 ) )
  {
    spell_power_mod.direct = data().effectN( 2 ).sp_coeff();
    aoe                    = -1;
    background             = true;
    // NOTE: 2026-02-17 The AoE also seems to affect the main target (bug?)
    if ( !p->bugs )
      target_filter_callback = secondary_targets_only();
  }
};

struct soul_swipe_t : public soul_swipe_base_t
{
  soul_swipe_t( warlock_pet_t* p, std::string_view n ) : soul_swipe_base_t( n, p, p->find_spell( 1269049 ) )
  {
    // Actually just an auto attack with a 1s swing time. Simplifying the code doing it this way.
    trigger_gcd = 1_s;
    min_gcd = 0_s;

    spell_power_mod.direct = data().effectN( 1 ).sp_coeff();
    aoe                    = 0; // Single target spell
    impact_action          = new soul_swipe_aoe_t( p );
    add_child( impact_action );
  }
};

rampaging_demonic_soul_t::rampaging_demonic_soul_t( warlock_t* owner, std::string_view name )
  : warlock_pet_t( owner, name, PET_WARLOCK_RANDOM, true )
{
  npc_id = owner->hero.manifested_avarice_spell->effectN( 1 ).misc_value1();

  resource_regeneration             = regen_type::DISABLED;
  pet_affected_by.demonic_brutality = false;
  action_list_str                   = "soul_swipe";

  // 2026-08-26: Validated coefficients
  owner_coeff.sp_from_sp        = 1.0;

  is_implosion_candidate = false;
  // NOTE: 2026-07-11 Demonic Soul does not trigger Hellbent Commander (bug?)
  pet_triggers.hellbent_commander_heartbeat &= !bugs;
  pet_triggers.hellbent_commander_arise  &= !bugs;
  pet_triggers.hellbent_commander_demise &= !bugs;
  // NOTE: 2026-12-12 Demonic Soul does not count toward Sacrificed Souls (bug?)
  pet_triggers.sacrificed_souls &= !bugs;
}

void rampaging_demonic_soul_t::arise()
{
  // NOTE: 2026-12-12 Demonic Soul teleports to targets out of melee range (Soul Step), delaying its first Soul Swipe
  if ( o()->get_player_distance( *target ) > 5.0 )
    gcd_ready = sim->current_time() + rng().range( 0_ms, 850_ms );

  // In both cases it attacks from melee range
  current.distance = 1.0;

  warlock_pet_t::arise();
}

action_t* rampaging_demonic_soul_t::create_action( util::string_view name, util::string_view options_str )
{
  if ( name == "soul_swipe" )
    return new soul_swipe_t( this, name );

  return warlock_pet_t::create_action( name, options_str );
}
/// Rampaging Demonic Soul End

}  // namespace soul_harvester
}  // namespace pets
}  // namespace warlock
