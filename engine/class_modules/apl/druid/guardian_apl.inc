action_priority_list_t* precombat = p->get_action_priority_list( "precombat" );
action_priority_list_t* def = p->get_action_priority_list( "default" );
action_priority_list_t* bear = p->get_action_priority_list( "bear" );
action_priority_list_t* heart_of_the_wild = p->get_action_priority_list( "heart_of_the_wild" );
action_priority_list_t* feline_potential = p->get_action_priority_list( "feline_potential" );
action_priority_list_t* items = p->get_action_priority_list( "items" );
action_priority_list_t* racial = p->get_action_priority_list( "racial" );
action_priority_list_t* cooldowns = p->get_action_priority_list( "cooldowns" );

precombat->add_action( "bear_form,if=buff.bear_form.down&!talent.heart_of_the_wild.enabled","Snapshot raid buffed stats before combat begins and pre-potting is done." );
precombat->add_action( "cat_form,if=buff.bear_form.down&talent.heart_of_the_wild.enabled" );
precombat->add_action( "variable,name=trinket_sync_slot,value=1,if=trinket.1.has_cooldown&trinket.1.has_stat.any_dps&(!trinket.2.has_stat.any_dps|trinket.1.cooldown.duration>=trinket.2.cooldown.duration)|!trinket.2.has_cooldown" );
precombat->add_action( "variable,name=trinket_sync_slot,value=2,if=trinket.2.has_cooldown&trinket.2.has_stat.any_dps&(!trinket.1.has_stat.any_dps|trinket.2.cooldown.duration>trinket.1.cooldown.duration)|!trinket.1.has_cooldown" );

def->add_action( "retarget,target_if=max:target.health,line_cd=5,if=fight_style.dungeonroute","Executed every time the actor is available." );
def->add_action( "auto_attack" );
def->add_action( "call_action_list,name=cooldowns" );
def->add_action( "call_action_list,name=racial" );
def->add_action( "call_action_list,name=items" );
def->add_action( "call_action_list,name=bear" );

bear->add_action( "bear_form,if=!buff.bear_form.up&!buff.feline_potential.up&!talent.fluid_form.enabled" );
bear->add_action( "mangle,if=buff.cat_form.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=buff.gory_fur_ironfur.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=rage>=40&!talent.killing_blow.enabled&!buff.answered_calling.up&!buff.dream_conduit.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=(!buff.ironfur.up&rage>=40|rage>=80)&!talent.killing_blow.enabled&buff.answered_calling.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=(!buff.ironfur.up&rage>=40|buff.bs_inc.up&rage>=40)&!buff.answered_calling.up&talent.killing_blow.enabled&!buff.ravage.up&!buff.dream_conduit.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=(!buff.ironfur.up&rage>=40|buff.bs_inc.up&rage>=100)&buff.answered_calling.up&talent.killing_blow.enabled&!buff.ravage.up" );
bear->add_action( "thrash,target_if=refreshable|(dot.thrash.stack<5&talent.flashing_claws.rank=2|dot.thrash.stack<4&talent.flashing_claws.rank=1|dot.thrash.stack<3&!talent.flashing_claws.enabled)" );
bear->add_action( "thrash,if=buff.sundering_roar.up&(dot.thrash.stack<10&talent.flashing_claws.rank=2|dot.thrash.stack<9&talent.flashing_claws.rank=1|dot.thrash.stack<8&!talent.flashing_claws.enabled)" );
bear->add_action( "mangle,if=buff.answered_calling.up&(active_enemies=1|(buff.bs_inc.up&active_enemies=3))&talent.fount_of_strength.enabled" );
bear->add_action( "thrash,if=talent.lunar_calling.enabled|set_bonus.midnight_season_2_4pc&(active_enemies>1|buff.answered_calling.up)" );
bear->add_action( "maul,if=buff.dream_conduit.up&!talent.fount_of_strength.enabled&!buff.answered_calling.up" );
bear->add_action( "maul,if=rage>=55&talent.killing_blow.enabled&!buff.answered_calling.up" );
bear->add_action( "maul,if=rage>=80&talent.killing_blow.enabled&buff.answered_calling.up" );
bear->add_action( "maul,if=buff.gory_fur_maul.up&talent.raze.enabled" );
bear->add_action( "maul,if=buff.gory_fur_maul.up&!talent.raze.enabled&active_enemies<3" );
bear->add_action( "thrash,if=active_enemies>=3&talent.fount_of_strength.enabled" );
bear->add_action( "mangle,if=dot.red_moon.ticking|(buff.gorestained_claws.up|buff.answered_calling.up)&talent.fount_of_strength.enabled" );
bear->add_action( "call_action_list,name=heart_of_the_wild" );
bear->add_action( "call_action_list,name=feline_potential" );
bear->add_action( "red_moon,if=cooldown.mangle.up&!dot.red_moon.ticking&(!talent.convoke_the_spirits.enabled|talent.convoke_the_spirits.enabled&cooldown.convoke_the_spirits.remains>=5)" );
bear->add_action( "maul,if=!buff.ravage.up&rage>=90&talent.fount_of_strength.enabled&!talent.raze.enabled" );
bear->add_action( "mangle,if=buff.bs_inc.up|talent.red_moon.enabled&(cooldown.red_moon.remains>3&(((rage<88)&!talent.fount_of_strength.enabled)|((rage<83)&!talent.fount_of_strength.enabled&talent.soul_of_the_forest.enabled)|((rage<108)&talent.fount_of_strength.enabled)|((rage<103)&talent.fount_of_strength.enabled&talent.soul_of_the_forest.enabled)))" );
bear->add_action( "mangle,if=!talent.red_moon.enabled&(((rage<88)&!talent.fount_of_strength.enabled)|((rage<83)&!talent.fount_of_strength.enabled&talent.soul_of_the_forest.enabled)|((rage<108)&talent.fount_of_strength.enabled)|((rage<103)&talent.fount_of_strength.enabled&talent.soul_of_the_forest.enabled))" );
bear->add_action( "thrash" );
bear->add_action( "moonfire,if=talent.lunation.enabled&buff.bear_form.up&!talent.red_moon.enabled&(buff.galactic_guardian.up|active_enemies<3|refreshable)" );
bear->add_action( "swipe_bear,if=!talent.lunation.enabled|(talent.lunation.enabled&talent.red_moon.enabled)|talent.lunation.enabled&active_enemies>3" );

heart_of_the_wild->add_action( "cat_form,if=!buff.cat_form.up&!talent.fluid_form.enabled&cooldown.heart_of_the_wild.up&talent.heart_of_the_wild.enabled&(active_enemies<=5&talent.moonkin_form.enabled|!talent.moonkin_form.enabled)&(rage<30&!talent.fount_of_strength.enabled|talent.fount_of_strength.enabled)" );
heart_of_the_wild->add_action( "rake,if=!buff.cat_form.up&talent.fluid_form.enabled&cooldown.heart_of_the_wild.up&talent.heart_of_the_wild.enabled&(active_enemies<=5&talent.moonkin_form.enabled|!talent.moonkin_form.enabled)" );
heart_of_the_wild->add_action( "moonkin_form,if=!buff.moonkin_form.up&cooldown.heart_of_the_wild.up&active_enemies>=6&talent.moonkin_form.enabled" );

feline_potential->add_action( "ferocious_bite,if=(buff.cat_form.up&buff.feline_potential.up&buff.bs_inc.up&!dot.rip.refreshable)" );
feline_potential->add_action( "rake,if=!buff.cat_form.up&talent.fluid_form.enabled&buff.feline_potential_counter.stack=6&talent.wildpower_surge.enabled&active_enemies<=2" );
feline_potential->add_action( "rip,if=(buff.cat_form.up&buff.feline_potential.up)&active_enemies<=2" );
feline_potential->add_action( "mangle,if=((buff.bs_inc.up&buff.feline_potential_counter.stack<6&talent.wildpower_surge.enabled))" );
feline_potential->add_action( "shred,if=(buff.feline_potential_counter.stack=6&!buff.cat_form.up&!dot.rake.refreshable&talent.fluid_form.enabled)" );
feline_potential->add_action( "rake,if=(buff.feline_potential_counter.stack=6&!buff.cat_form.up&talent.fluid_form.enabled)" );

items->add_action( "potion,if=!potion.liquid_luster&buff.bs_inc.remains>=20" );
items->add_action( "potion,if=potion.liquid_luster&(cooldown.bs_inc.remains<=10|buff.bs_inc.remains>=20)&(!raid_event.adds.up|raid_event.adds.remains>=30)" );
items->add_action( "use_item,name=voracious_heart_of_ulatek,use_off_gcd=1,if=buff.bs_inc.remains>=20" );
items->add_action( "use_item,name=vile_vial_of_volatile_venom,use_off_gcd=1,if=buff.bs_inc.remains>=15" );
items->add_action( "use_item,name=freightrunners_flask,use_off_gcd=1,if=buff.bs_inc.remains>=15" );
items->add_action( "use_items,slots=trinket1,if=(variable.trinket_sync_slot=1&(buff.bs_inc.up|(!talent.ursocs_guidance.enabled&!cooldown.bs_inc.up))|(variable.trinket_sync_slot=2&(!trinket.2.cooldown.ready|(!buff.bs_inc.up&!cooldown.bs_inc.ready)))|!variable.trinket_sync_slot)" );
items->add_action( "use_items,slots=trinket2,if=(variable.trinket_sync_slot=2&(buff.bs_inc.up|(!talent.ursocs_guidance.enabled&!cooldown.bs_inc.up))|(variable.trinket_sync_slot=1&(!trinket.1.cooldown.ready|(!buff.bs_inc.up&!cooldown.bs_inc.ready)))|!variable.trinket_sync_slot)" );

racial->add_action( "blood_fury" );
racial->add_action( "berserking" );
racial->add_action( "fireblood" );
racial->add_action( "ancestral_call" );

cooldowns->add_action( "bristling_fur,if=!target.cooldown.pause_action.remains&cooldown.mangle.remains&cooldown.thrash.remains&(rage<60&talent.killing_blow.enabled|rage<40&!talent.killing_blow.enabled)&!buff.ravage.up" );
cooldowns->add_action( "barkskin,if=buff.bear_form.up" );
cooldowns->add_action( "lunar_beam" );
cooldowns->add_action( "heart_of_the_wild,if=(active_enemies<=5&talent.moonkin_form.enabled&buff.cat_form.up|!talent.moonkin_form.enabled&buff.cat_form.up)|buff.moonkin_form.up&active_enemies>=6&talent.moonkin_form.enabled" );
cooldowns->add_action( "convoke_the_spirits,if=buff.bear_form.up" );
cooldowns->add_action( "sundering_roar,if=(dot.thrash.stack>4&talent.flashing_claws.rank=2|dot.thrash.stack>3&talent.flashing_claws.rank=1|dot.thrash.stack>2&!talent.flashing_claws.enabled)&!cooldown.thrash.up" );
cooldowns->add_action( "berserk,if=!cooldown.thrash.up&((fight_style.dungeonroute&raid_event.pull.remains>=15)|(!fight_style.dungeonroute&(!raid_event.adds.up|raid_event.adds.remains>=15)))" );
cooldowns->add_action( "wild_guardian,if=!buff.answered_calling.up&(buff.lunar_beam.up|!talent.fount_of_strength.enabled)" );
cooldowns->add_action( "frenzied_regeneration,use_off_gcd=1,if=buff.bear_form.up&health.pct<60&!dot.frenzied_regeneration.ticking" );
cooldowns->add_action( "survival_instincts,use_off_gcd=1,if=buff.bear_form.up&health.pct<35&!buff.survival_instincts.up" );
