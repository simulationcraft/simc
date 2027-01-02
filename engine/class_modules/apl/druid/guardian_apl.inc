action_priority_list_t* precombat = p->get_action_priority_list( "precombat" );
action_priority_list_t* def = p->get_action_priority_list( "default" );
action_priority_list_t* variables = p->get_action_priority_list( "variables" );
action_priority_list_t* bear = p->get_action_priority_list( "bear" );
action_priority_list_t* heart_of_the_wild = p->get_action_priority_list( "heart_of_the_wild" );
action_priority_list_t* items = p->get_action_priority_list( "items" );
action_priority_list_t* racial = p->get_action_priority_list( "racial" );
action_priority_list_t* cooldowns = p->get_action_priority_list( "cooldowns" );

precombat->add_action( "bear_form,if=!talent.heart_of_the_wild","Snapshot raid buffed stats before combat begins and pre-potting is done." );
precombat->add_action( "cat_form,if=buff.bear_form.down&talent.heart_of_the_wild" );
precombat->add_action( "variable,name=sync_slot,value=1,if=trinket.1.has_use_buff&(!trinket.2.has_use_buff|trinket.1.cooldown.duration>=trinket.2.cooldown.duration)","If neither use grants a stat buff, leave both slots free." );
precombat->add_action( "variable,name=sync_slot,value=2,if=trinket.2.has_use_buff&!variable.sync_slot" );

def->add_action( "retarget,target_if=max:target.health,line_cd=5,if=fight_style.dungeonroute","Executed every time the actor is available." );
def->add_action( "auto_attack" );
def->add_action( "call_action_list,name=cooldowns" );
def->add_action( "call_action_list,name=racial" );
def->add_action( "call_action_list,name=items" );
def->add_action( "call_action_list,name=variables" );
def->add_action( "call_action_list,name=bear" );

variables->add_action( "variable,name=mangle_first,value=active_enemies=1|buff.bs_inc.up&active_enemies<=3","Favor Mangle on one target, or up to three during Berserk or Incarnation." );
variables->add_action( "variable,name=maul_allowed,value=talent.raze|active_enemies<=2","Use Maul on up to two targets, or Raze at any target count." );

bear->add_action( "bear_form,if=!buff.feline_potential.up&!talent.fluid_form" );
bear->add_action( "rip,if=buff.feline_potential.up&active_enemies<=2&refreshable" );
bear->add_action( "ferocious_bite,if=buff.feline_potential.up" );
bear->add_action( "mangle,if=buff.cat_form.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=!buff.ironfur.up|rage.deficit<=15|buff.gory_fur_ironfur.up" );
bear->add_action( "ironfur,use_off_gcd=1,if=buff.ravage.down&buff.dream_conduit.down&buff.answered_calling.down&(!talent.killing_blow|buff.bs_inc.up)" );
bear->add_action( "thrash,target_if=refreshable|dot.thrash.stack<3+talent.flashing_claws.rank" );
bear->add_action( "thrash,if=buff.sundering_roar.up&dot.thrash.stack<8+talent.flashing_claws.rank" );
bear->add_action( "mangle,if=variable.mangle_first&talent.strike_for_the_heart&buff.answered_calling.up&(active_enemies>1|!talent.red_moon|cooldown.red_moon.remains>=cooldown.mangle.duration)","On one target, keep Mangle ready for the next Red Moon." );
bear->add_action( "thrash,if=talent.lunar_calling|set_bonus.midnight_season_2_4pc&(active_enemies>1|buff.answered_calling.up)","With S2 4pc, prioritize Rampant Thorn on multiple targets and during Answered Calling." );
bear->add_action( "mangle,if=dot.red_moon.ticking&active_enemies=1" );
bear->add_action( "maul,max_rage=1,if=buff.ravage.up|buff.dream_conduit.up&buff.answered_calling_summon.down","Dream Conduit can summon the next spirit once the current one is gone." );
bear->add_action( "mangle,if=dot.red_moon.ticking" );
bear->add_action( "maul,max_rage=1,if=talent.raze&(buff.answered_calling.down|buff.gory_fur_maul.up)","Keep Raze available for cleave, including Gory Fur procs during Answered Calling." );
bear->add_action( "maul,max_rage=1,if=active_enemies<=2&buff.answered_calling.down&(!talent.killing_blow|buff.gory_fur_maul.up)","With Killing Blow, hold Maul until Gory Fur or 20 Rage from the cap." );
bear->add_action( "maul,max_rage=1,if=variable.maul_allowed&talent.killing_blow&rage.deficit<=20","Spend before Rage caps, even during Answered Calling." );
bear->add_action( "thrash,if=active_enemies>=3&(buff.answered_calling.up|buff.bs_inc.down)" );
bear->add_action( "call_action_list,name=heart_of_the_wild" );
bear->add_action( "red_moon,if=!dot.red_moon.ticking&(!talent.convoke_the_spirits|cooldown.convoke_the_spirits.remains>=5)" );
bear->add_action( "mangle,if=variable.mangle_first" );
bear->add_action( "thrash" );
bear->add_action( "mangle" );
bear->add_action( "maul,max_rage=1,if=variable.maul_allowed" );
bear->add_action( "moonfire,cycle_targets=1,if=hero_tree.elunes_chosen&!talent.red_moon&!buff.bs_inc.up&active_enemies>=2&!dot.moonfire.ticking" );
bear->add_action( "moonfire,if=hero_tree.elunes_chosen&buff.bear_form.up&!talent.red_moon&(buff.galactic_guardian.up|active_enemies<3|refreshable)" );
bear->add_action( "moonfire,if=hero_tree.druid_of_the_claw&buff.galactic_guardian.up&!talent.red_moon" );
bear->add_action( "swipe_bear,if=!hero_tree.elunes_chosen|talent.red_moon|active_enemies>3" );

heart_of_the_wild->add_action( "cat_form,if=!talent.fluid_form&cooldown.heart_of_the_wild.up&talent.heart_of_the_wild&(active_enemies<=5|!talent.moonkin_form)&rage<30" );
heart_of_the_wild->add_action( "rake,if=!buff.cat_form.up&talent.fluid_form&cooldown.heart_of_the_wild.up&talent.heart_of_the_wild&(active_enemies<=5|!talent.moonkin_form)" );
heart_of_the_wild->add_action( "moonkin_form,if=talent.heart_of_the_wild&cooldown.heart_of_the_wild.up&active_enemies>=6" );

items->add_action( "potion,if=!potion.liquid_luster&buff.bs_inc.remains>=20" );
items->add_action( "potion,if=potion.liquid_luster&active_enemies>0&(fight_remains<=30|(cooldown.bs_inc.remains<=10|buff.bs_inc.remains>=20)&(!raid_event.adds.up|raid_event.adds.remains>=30))","Use Liquid Luster in the last 30 seconds if the next burst would come too late." );
items->add_action( "use_item,name=voracious_heart_of_ulatek,use_off_gcd=1,if=buff.bs_inc.remains>=20" );
items->add_action( "use_item,name=vile_vial_of_volatile_venom,use_off_gcd=1,if=buff.bs_inc.remains>=15" );
items->add_action( "use_item,name=freightrunners_flask,use_off_gcd=1,if=buff.bs_inc.remains>=15" );
items->add_action( "use_items,slots=trinket1,if=!variable.sync_slot|variable.sync_slot=1&(buff.bs_inc.up|fight_remains<=20|!talent.ursocs_guidance&!cooldown.bs_inc.up)|variable.sync_slot=2&(!trinket.2.cooldown.ready|buff.bs_inc.down&!cooldown.bs_inc.ready)","Avoid blocking the synced trinket with the other slot." );
items->add_action( "use_items,slots=trinket2,if=!variable.sync_slot|variable.sync_slot=2&(buff.bs_inc.up|fight_remains<=20|!talent.ursocs_guidance&!cooldown.bs_inc.up)|variable.sync_slot=1&(!trinket.1.cooldown.ready|buff.bs_inc.down&!cooldown.bs_inc.ready)" );

racial->add_action( "blood_fury" );
racial->add_action( "berserking" );
racial->add_action( "fireblood" );
racial->add_action( "ancestral_call" );

cooldowns->add_action( "bristling_fur,if=!target.cooldown.pause_action.remains&cooldown.mangle.remains&cooldown.thrash.remains&(rage<40|rage<60&talent.killing_blow)&!buff.ravage.up" );
cooldowns->add_action( "barkskin,if=buff.bear_form.up" );
cooldowns->add_action( "lunar_beam" );
cooldowns->add_action( "heart_of_the_wild,if=buff.cat_form.up&(active_enemies<=5|!talent.moonkin_form)|buff.moonkin_form.up&active_enemies>=6&talent.moonkin_form" );
cooldowns->add_action( "convoke_the_spirits,if=buff.bear_form.up" );
cooldowns->add_action( "sundering_roar,if=dot.thrash.stack>=3+talent.flashing_claws.rank&!cooldown.thrash.up&buff.answered_calling.up" );
cooldowns->add_action( "berserk,if=!cooldown.thrash.up&(fight_style.dungeonroute&raid_event.pull.remains>=15|!fight_style.dungeonroute&active_enemies>0&(!raid_event.invulnerable.up&raid_event.invulnerable.in>=15|raid_event.adds.remains>=15|fight_remains<15))","Spend Thrash before Berserk or Incarnation resets its cooldown." );
cooldowns->add_action( "wild_guardian,use_off_gcd=1" );
cooldowns->add_action( "frenzied_regeneration,use_off_gcd=1,if=buff.bear_form.up&health.pct<60&!dot.frenzied_regeneration.ticking" );
cooldowns->add_action( "survival_instincts,use_off_gcd=1,if=buff.bear_form.up&health.pct<35&!buff.survival_instincts.up" );
