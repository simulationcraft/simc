from collections import defaultdict
import logging
import math

from dbc import db, util, constants

# Simple cache for raw filter results
_CACHE = { }

class DataSet:
    def __init__(self, opts):
        self._options = opts

    def _filter(self, **kwargs):
        raise NotImplementedError

    def db(self, dbname):
        return db.datastore(self._options).get(dbname)

    def db_exists(self, dbname):
        return db.datastore(self._options).exists(dbname)

    def ids(self, **kwargs):
        raise NotImplementedError

    def get(self, **kwargs):
        if not self.__class__.__name__ in _CACHE:
            _CACHE[self.__class__.__name__] = self._filter(**kwargs)

        return _CACHE[self.__class__.__name__]

class RacialSpellSet(DataSet):
    def _filter(self, **kwargs):
        _data = []

        for v in self.db('SkillLineAbility').values():
            if v.id_parent not in util.race_skills():
                continue

            if v.ref('id_spell').id == 0:
                continue

            if util.is_blacklisted(spell_name = v.ref('id_spell').name):
                continue

            _data.append(v)

        return _data

    def ids(self, **kwargs):
        return list(set(v.id_spell for v in self.get()))

class ActiveClassSpellSet(DataSet):
    def get_trigger_spells(self, spell_id, effect, set_):
        if effect.trigger_spell == 0:
            return set_

        for e in effect.ref('trigger_spell').children('SpellEffect'):
            if e.trigger_spell != spell_id and e.trigger_spell not in set_:
                set_ = self.get_trigger_spells(e.trigger_spell, e, set_)

        set_.add(effect.trigger_spell)
        return set_

    def valid_misc(self, skill_line_ability, spell):
        misc = spell.children('SpellMisc')

        if len(misc) == 0:
            return False

        m = misc[0]
        if m.flags_1 & 0x40:
            return False

        if m.flags_1 & 0x80:
            return False

        if skill_line_ability and skill_line_ability.acquire_method not in [2, 4]:
            return False

        return True

    def valid_spell(self, skill_line_ability, spell):
        if util.is_blacklisted(spell_name = spell.name):
            return False

        return self.valid_misc(skill_line_ability, spell)

    def _filter(self, **kwargs):
        trigger_spells = set()
        _data = []

        for data in self.db('SpecializationSpells').values():
            if data.ref('spec_id').class_id == 0:
                continue

            if not self.valid_spell(None, data.ref('spell_id')):
                continue

            for effect in data.ref('spell_id').children('SpellEffect'):
                trigger_spells = self.get_trigger_spells(data.spell_id, effect, trigger_spells)

            if data.spell_id in trigger_spells:
                continue

            _data += [(data.ref('spec_id'), data.ref('spell_id'), data.ref('replace_spell_id'))]

        for data in self.db('SkillLineAbility').values():
            if data.id_skill == 0 or data.id_skill not in util.class_skills():
                continue

            if data.acquire_method in [3]:
                continue

            if not self.valid_spell(data, data.ref('id_spell')):
                continue

            for effect in data.ref('id_spell').children('SpellEffect'):
                trigger_spells = self.get_trigger_spells(data.id_spell, effect, trigger_spells)

            if data.id_spell in trigger_spells:
                continue

            entry = (
                util.class_id(player_skill=data.id_skill),
                data.ref('id_spell'),
                data.ref('id_replace')
            )

            if entry not in _data:
                _data.append(entry)

        for active_spell in constants.ACTIVE_SPELL_WHITELIST:
            spell = self.db('Spell')[active_spell]
            if spell.id != active_spell:
                continue

            class_id = util.class_id(family = spell.child_ref('SpellClassOptions').family)
            if class_id == -1:
                continue

            entry = (class_id, spell, self.db('Spell').default())

            if entry not in _data:
                _data.append(entry)

        return _data

    def ids(self, **kwargs):
        ids = set()
        for v in self.get():
            ids.add(v[1].id)
            if v[1].id != 0:
                ids.add(v[2].id)

        return list(ids)

class PetActiveSpellSet(ActiveClassSpellSet):
    def _filter(self, **kwargs):
        trigger_spells = set()
        _data = []
        specialization_spells = [
            e.spell_id for e in self.db('SpecializationSpells').values() if e.parent_record().id > 0
        ]

        pet_skill_categories = [v for cls_ in constants.PET_SKILL_CATEGORIES for v in cls_]

        for data in self.db('SkillLineAbility').values():
            if data.acquire_method in [3]:
                continue

            class_id = util.class_id(pet_skill = data.id_skill)
            if class_id == -1:
                continue

            if not self.valid_spell(data, data.ref('id_spell')):
                continue

            if data.id_spell in trigger_spells:
                continue

            if data.id_spell in specialization_spells:
                continue

            for effect in data.ref('id_spell').children('SpellEffect'):
                trigger_spells = self.get_trigger_spells(data.id_spell, effect, trigger_spells)

            entry = (class_id, data.id_spell)

            if len([v[1] for v in _data if v[0] == class_id and v[1] == data.id_spell]) == 0:
                _data.append(entry)

        return _data

    def ids(self, **kwargs):
        return list(set(v[1] for v in self.get()))

class MasterySpellSet(DataSet):
    def _filter(self, **kwargs):
        _data = []

        for v in self.db('ChrSpecialization').values():
            if v.ref('id_mastery_1').id == 0:
                continue

            _data.append(v)

        return _data

    def ids(self, **kwargs):
        return list(set(v.id_mastery_1 for v in self.get()))

class RankSpellSet(DataSet):
    def _filter(self, **kwargs):
        _data = []

        # TODO: Remove after 12.2
        is_12_2 = not self.db_exists('SpellName')

        for data in self.db('SpecializationSpells').values():
            if data.ref('spec_id').class_id == 0:
                continue

            spell_text = self.db('Spell')[data.spell_id]
            if is_12_2:
                if 'Rank' not in str(spell_text.name_subtext):
                    continue
            else:
                if 'Rank' not in str(spell_text.name):
                    continue

            _data += [(
                data.ref('spec_id').class_id,
                data.spec_id, data.ref('spell_id'),
                data.ref('replace_spell_id')
            )]

        for data in self.db('SkillLineAbility').values():
            if data.id_skill == 0 or data.id_skill not in util.class_skills():
                continue

            if data.acquire_method in [3]:
                continue

            spell_text = self.db('Spell')[data.id_spell]
            if is_12_2:
                if 'Rank' not in str(spell_text.name_subtext):
                    continue
            else:
                if 'Rank' not in str(spell_text.name):
                    continue

            entry = (
                util.class_id(player_skill=data.id_skill),
                0,
                data.ref('id_spell'),
                data.ref('id_replace')
            )

            if entry not in _data:
                _data.append(entry)

        return _data

class TemporaryEnchantItemSet(DataSet):
    def _filter(self, **kwargs):
        items = list()

        # TODO: Remove after 12.2
        _spell_db_name = 'SpellName'

        if self.db_exists('SpellName'):
            _spell_db_name = 'SpellName'
        else:
            _spell_db_name = 'Spell'

        for effect in self.db('ItemEffect').values():
            item = effect.child_ref('ItemXItemEffect').parent_record()
            item2 = self.db('Item')[item.id]
            if item.id == 0:
                continue

            spell_effects = effect.ref('id_spell').children('SpellEffect')

            temporary_enchant_effects = [
                e.type == 54 for e in spell_effects
            ]

            # Skip any temporary enchants that modify skills, they are (for our
            # purposes) fishing temp enchants, and useless
            if True not in temporary_enchant_effects:
                continue

            enchant_id = spell_effects[temporary_enchant_effects.index(True)].misc_value_1
            enchant = self.db('SpellItemEnchantment')[enchant_id]
            if enchant.id == 0:
                continue

            # Collect enchant spells
            enchant_spells = []
            for index in range(1, 4):
                type_ = getattr(enchant, 'type_{}'.format(index))
                prop_ = getattr(enchant, 'id_property_{}'.format(index))
                if type_ in [1, 3, 7] and prop_:
                    spell = self.db(_spell_db_name)[prop_]
                    if spell.id != 0:
                        enchant_spells.append(self.db(_spell_db_name)[prop_])

            # Skip any enchant that has a spell that modifies a skill
            mod_skill_effects = [
                e.sub_type == 30 for s in enchant_spells for e in s.children('SpellEffect')
            ]

            if True in mod_skill_effects:
                continue

            items.append((item, effect.ref('id_spell'), enchant_id, item2.ref('id_crafting_quality').tier))

        return items

    def ids(self):
        return list(set(v[0] for v in self.get()))

class TraitSet(DataSet):
    # NOTE: assumption is that sub tree ID is at least 5, so there is no conflict with tree enum
    def _coord_key(self, entry, spec):
        key_1 = entry['tree']

        if key_1 == 3:
            key_1 = entry['node'].id_trait_sub_tree

        return (key_1, entry['class_'], spec)

    def _filter(self, **kwargs):
        _spec_map = dict(
            (entry.id_parent, entry.id_spec) for entry in self.db('SpecSetMember').values()
        )

        # List of SkillLineXTraitTree entries related to player skills
        _trait_skills = [
            entry for entry in self.db('SkillLineXTraitTree').values()
                if util.class_id(player_skill=entry.id_skill_line) != -1
        ]

        # Map of TraitTree entries
        _trait_trees = dict(
            (data.id_trait_tree, (data.ref('id_trait_tree'), data.id_skill_line))
                for data in _trait_skills
        )

        # 12.0.7 omnium folio
        if 1186 in self.db('TraitTree'):
            _trait_trees[1186] = (self.db('TraitTree')[1186], 0)

        # Map TraitTreeNodeGroups to "tree indices" based on the trait tree currency used
        _trait_node_group_map = dict()
        for entry in self.db('TraitTreeXTraitCurrency').values():
            if entry.id_trait_tree not in _trait_trees:
                continue

            currency = entry.ref('id_trait_currency')
            if currency.id == 0:
                continue

            costs = currency.child_refs('TraitCost')
            if len(costs) == 0:
                continue

            for cost in costs:
                node_groups = cost.child_ref('TraitNodeGroupXTraitCost')
                if node_groups.id == 0:
                    continue

                index = 0
                if currency.flags == 0x4:
                    index = 1
                elif currency.flags == 0x8:
                    index = 2
                _trait_node_group_map[node_groups.id_trait_node_group] = index

        # Map of trait_node_id, node_data
        _trait_nodes = dict()

        # Map of trait_node_group_id, group_data
        _trait_node_groups = dict(
            (entry.id, {'group': entry, 'nodes': {}, 'cond': set()})
                for tree, id_skill in _trait_trees.values()
                    for entry in tree.child_refs('TraitNodeGroup')
        )
        _trait_node_groups[0] = {'nodes': {}, 'cond': set()}

        # Map TraitNode entries to TraitNodeGroups
        for data in self.db('TraitNodeGroupXTraitNode').values():
            group_id = data.id_trait_node_group
            node_id = data.id_trait_node

            if group_id not in _trait_node_groups:
                continue

            if node_id not in _trait_nodes:
                _trait_nodes[node_id] = {
                    'node': data.ref('id_trait_node'),
                    'index': data.index,
                    'cond': set(),
                    'entries': set()
                }

            _trait_node_groups[group_id]['nodes'][node_id] = _trait_nodes[node_id]

        # Add in nodes with no group
        for data in self.db('TraitNode').values():
            if data.id_trait_tree not in _trait_trees:
                continue

            node_id = data.id

            if node_id not in _trait_nodes:
                _trait_nodes[node_id] = {
                    'node': data,
                    'cond': set(),
                    'entries': set()
                }

                # Use group 0 to hold the nodes with no group
                _trait_node_groups[0]['nodes'][node_id] = _trait_nodes[node_id]

        # Collect TraitCond entries for each used TraitNodeGroup
        for data in self.db('TraitNodeGroupXTraitCond').values():
            group_id = data.id_trait_node_group
            if group_id not in _trait_node_groups:
                continue

            _trait_node_groups[group_id]['cond'].add(data.ref('id_trait_cond'))

        # Collect TraitCond entries for each used TraitNode
        for data in self.db('TraitNodeXTraitCond').values():
            node_id = data.id_trait_node

            if node_id not in _trait_nodes:
                continue

            _trait_nodes[node_id]['cond'].add(data.ref('id_trait_cond'))

        # Collect TraitNodeEntry entries for each used TraitNode
        for data in self.db('TraitNodeXTraitNodeEntry').values():
            node_id = data.id_trait_node

            if node_id not in _trait_nodes:
                continue

            # TraitNodeXTraitNodeEntry.id is needed in order to resolve any selection index clashes
            entry = (data.ref('id_trait_node_entry'), data.id)
            _trait_nodes[node_id]['entries'].add(entry)

        # A map of trait_node_entry_id, trait_data
        _traits = defaultdict(lambda: {
            'spell': None,
            'specs': set(),
            'starter': set(),
            'class_': 0,
            'node': None,
            'definition': None,
            'entry': None,
            'groups': set(),
            'tree': 0,
            'row': -1,
            'col': -1,
            'selection_index': 0,
            'req_points': 0,
            'is_granted': False
        })

        for group in _trait_node_groups.values():
            class_id = 0
            tree_index = 1 # If a node has no groups, assume it is in the class tree.
            if 'group' in group:
                class_id = util.class_id(player_skill=_trait_trees[group['group'].id_parent][1])
                tree_index = _trait_node_group_map.get(group['group'].id, 0)

            group_specs = set(_spec_map.get(cond.id_spec_set, 0)
                for cond in group['cond'] if cond.type == 1
            )

            group_starter = set(_spec_map.get(cond.id_spec_set, 0)
                for cond in group['cond'] if cond.type == 2
            )

            group_granted = any(cond.type == 2 for cond in group['cond'])

            for node in group['nodes'].values():
                node_class_id = class_id if class_id else util.class_id(player_skill=_trait_trees[node['node'].id_parent][1])

                node_specs = set(_spec_map.get(cond.id_spec_set, 0)
                    for cond in node['cond'] if cond.type == 1
                )

                node_starter = set(_spec_map.get(cond.id_spec_set, 0)
                    for cond in node['cond'] if cond.type == 2
                )

                node_granted = any(cond.type == 2 for cond in node['cond'])

                # tree type enum: 0 = invald, 1 = class, 2 = spec, 3 = hero, 4 = selection, 5 = max, 6 = expansion
                # tree selection nodes are type 3
                if node['node'].type == 3:
                    tree_index = 4
                # hero tree nodes have a non-zero TraitNode.id_trait_sub_tree
                elif node['node'].id_trait_sub_tree != 0:
                    tree_index = 3
                # 12.0.7 omnium folio traits
                elif node['node'].id_trait_tree == 1186:
                    tree_index = 6
                    node_class_id = 0

                for entry, db2_id in node['entries']:
                    key = entry.id
                    definition = entry.ref('id_trait_definition')

                    if 'group' in group:
                        _traits[key]['groups'].add(group['group'])
                    _traits[key]['node'] = node['node']
                    _traits[key]['entry'] = entry
                    _traits[key]['definition'] = definition
                    _traits[key]['spell'] = definition.ref('id_spell')
                    _traits[key]['class_'] = node_class_id
                    _traits[key]['specs'] |= group_specs | node_specs
                    _traits[key]['specs'].discard(0)
                    _traits[key]['starter'] |= group_starter | node_starter
                    _traits[key]['starter'].discard(0)
                    _traits[key]['is_granted'] |= group_granted | node_granted

                    if tree_index != 0 and _traits[key]['tree'] == 0:
                        _traits[key]['tree'] = tree_index

                    _traits[key]['req_points'] = max([_traits[key]['req_points']] + [cond.req_points for cond in (node['cond'] | group['cond'])])

                    # Note that it's possible to have nodes with entries that have the same selection index.
                    # In such cases it seems random which entry the game assigns as the first entry, and this
                    # can vary build by build with no changes to the underlying data.
                    _traits[key]['selection_index'] = entry.child_ref('TraitNodeXTraitNodeEntry').index

        _coords = {}
        _x_map = {}
        _y_map = {}
        for entry in _traits.values():
            if entry['tree'] == 0:
                continue

            for spec in entry['specs'] | set((0,)):
                if entry['tree'] == 2 and spec == 0:
                    continue

                if entry['tree'] == 1 and spec != 0:
                    continue

                key = self._coord_key(entry, spec)

                if key not in _coords:
                    _coords[key] = {
                        "y": set(),
                        "x": set()
                    }
                    _x_map[key] = {}
                    _y_map[key] = {}

                pos_x = round(entry['node'].pos_x, -2)
                pos_y = round(entry['node'].pos_y, -2)

                # Some trees have unused nodes with negative coordinates.
                if pos_y < 0:
                    continue

                # assume up to +/-50 pixel variance in data coordinate values
                # _coords[key]["x"] and ["y"] contains all potential grid coordinates of the tree
                # _x_map and _y_map are used to fast access the nearest grid coordinate to the data coordinate
                if pos_x not in _x_map[key]:
                    new_x = True
                    for _x in _coords[key]["x"]:
                        if abs(_x - pos_x) < 50:
                            _x_map[key][pos_x] = _x
                            new_x = False
                            continue

                    if new_x:
                        _coords[key]["x"].add(pos_x)
                        _x_map[key][pos_x] = pos_x

                if pos_y not in _y_map[key]:
                    new_y = True
                    for _y in _coords[key]["y"]:
                        if abs(_y - pos_y) < 50:
                            _y_map[key][pos_y] = _y
                            new_y = False
                            continue

                    if new_y:
                        _coords[key]["y"].add(pos_y)
                        _y_map[key][pos_y] = pos_y

        for v in _coords.values():
            for key, data in v.items():
                v[key] = sorted(list(data))

        """
        for tree in sorted(_coords.keys()):
            print(tree)
            treedata = _coords[tree]
            for row in sorted(treedata.keys()):
                rowdata = treedata[row]
                print(f'  {row}: {rowdata}')
        """

        for entry in _traits.values():
            for spec in entry['specs'] | set((0,)):
                if entry['tree'] == 2 and spec == 0:
                    continue

                if entry['tree'] == 1 and spec != 0:
                    continue

                key = self._coord_key(entry, spec)

                if key not in _coords:
                    continue

                pos_x = round(entry['node'].pos_x, -2)
                pos_y = round(entry['node'].pos_y, -2)

                # Some trees have unused nodes with negative coordinates.
                if pos_y < 0:
                    continue

                entry['row'] = _coords[key]["y"].index(_y_map[key][pos_y]) + 1
                entry['col'] = _coords[key]["x"].index(_x_map[key][pos_x]) + 1

        return _traits

    def ids(self):
        return [ v['spell'].id for v in self.get().values() ]

class PermanentEnchantItemSet(DataSet):
    def _get_enchant_effect(self, spell_db_name, spell_id, effect_type):
        _spell = self.db(spell_db_name)[spell_id]
        if _spell.id == 0:
            return None

        _spell_effects = _spell.children('SpellEffect')
        _effects = [e.type == effect_type for e in _spell_effects]

        if True not in _effects:
            return None

        return _spell_effects[_effects.index(True)]

    def _get_item_enchant(self, item_id):
        _item = self.db('ItemSparse')[item_id]
        if _item.id == 0:
            return None, None

        for effect_map_ref in _item.children('ItemXItemEffect'):
            _effect = self.get_unranked_enchant_effect(effect_map_ref.ref('id_item_effect').id_spell)
            if _effect is None:
                continue

            _enchant = self.db('SpellItemEnchantment')[_effect.misc_value_1]
            if _enchant.id == 0:
                continue

            _enchant_sei = _spell.child_ref('SpellEquippedItems')
            if _enchant_sei.id == 0:
                continue

            return _enchant, _enchant_sei

        return None, None

    def _filter(self, **kwargs):
        items = set()

        # TODO: Remove after 12.2
        _spell_db_name = 'SpellName'

        if self.db_exists('SpellName'):
            _spell_db_name = 'SpellName'
        else:
            _spell_db_name = 'Spell'

        # Professions + "Runeforging"
        _skill_line_ids = [ 164, 165, 171, 197, 202, 333, 755, 773, 960 ]
        _spells = []

        enchants = {}

        for skill in self.db('SkillLineAbility').values():
            if skill.id_skill not in _skill_line_ids:
                continue

            enchant_spell = skill.ref('id_spell')
            if enchant_spell.id == 0:
                continue

            tokenized_name = util.tokenize(enchant_spell.name)

            unranked_effect = self._get_enchant_effect(_spell_db_name, enchant_spell.id, 53)
            unranked_item = self._get_enchant_effect(_spell_db_name, enchant_spell.id, 24)
            ranked_effect = self._get_enchant_effect(_spell_db_name, enchant_spell.id, 301)
            ranked_item = self._get_enchant_effect(_spell_db_name, enchant_spell.id, 288)

            if unranked_effect is not None:
                _enchant = self.db('SpellItemEnchantment')[unranked_effect.misc_value_1]
                if _enchant.id == 0:
                    continue

                _enchant_sei = enchant_spell.child_ref('SpellEquippedItems')
                if _enchant_sei.id == 0:
                    continue

                _key = (tokenized_name, 0, _enchant.id, _enchant_sei.item_class,
                        _enchant_sei.mask_inv_type, _enchant_sei.mask_sub_class)

                if _key not in enchants:
                    enchants[_key] = (_enchant, _enchant_sei)

            elif unranked_item is not None:
                for item_effect_map_ref in unranked_item.ref('item_type').children('ItemXItemEffect'):
                    _spell = item_effect_map_ref.ref('id_item_effect').ref('id_spell')
                    if _spell.id == 0:
                        continue

                    _effect = self._get_enchant_effect(_spell_db_name, _spell.id, 53)
                    if _effect is None:
                        continue

                    _enchant = self.db('SpellItemEnchantment')[_effect.misc_value_1]
                    if _enchant.id == 0:
                        continue

                    _enchant_sei = _spell.child_ref('SpellEquippedItems')
                    if _enchant_sei.id == 0:
                        continue

                    _key = (tokenized_name, 0, _enchant.id, _enchant_sei.item_class,
                            _enchant_sei.mask_inv_type, _enchant_sei.mask_sub_class)

                    if _key not in enchants:
                        enchants[_key] = (_enchant, _enchant_sei)

            elif ranked_effect is not None:
                _crafting_data = self.db('CraftingData')[ranked_effect.misc_value_1]
                if _crafting_data.id == 0:
                    continue

                for _entry in _crafting_data.children('CraftingDataEnchantQuality'):
                    _enchant = _entry.ref('id_spell_item_enchantment')
                    if _enchant.id == 0:
                        continue

                    _enchant_sei = enchant_spell.child_ref('SpellEquippedItems')
                    if _enchant_sei.id == 0:
                        continue

                    _key = (tokenized_name, _entry.ref('id_crafting_quality').tier, _enchant.id, _enchant_sei.item_class,
                            _enchant_sei.mask_inv_type, _enchant_sei.mask_sub_class)

                    if _key not in enchants:
                        enchants[_key] = (_enchant, _enchant_sei)

            elif ranked_item is not None:
                _crafting_data = self.db('CraftingData')[ranked_item.misc_value_1]
                if _crafting_data.id == 0:
                    continue

                for entry in _crafting_data.children('CraftingDataItemQuality'):
                    _item2 = self.db('Item')[entry.id_item]
                    if _item2.id == 0:
                        continue

                    for item_effect_map_ref in entry.ref('id_item').children('ItemXItemEffect'):
                        _spell = item_effect_map_ref.ref('id_item_effect').ref('id_spell')
                        _spell_effects = _spell.children('SpellEffect')
                        _effects = [e.type == 53 for e in _spell_effects]

                        if True not in _effects:
                            continue

                        _id_value = _spell_effects[_effects.index(True)].misc_value_1
                        _enchant = self.db('SpellItemEnchantment')[_id_value]
                        if _enchant.id == 0:
                            continue

                        _enchant_sei = _spell.child_ref('SpellEquippedItems')
                        if _enchant_sei.id == 0:
                            continue

                        _key = (tokenized_name, _item2.ref('id_crafting_quality').tier, _enchant.id, _enchant_sei.item_class,
                                _enchant_sei.mask_inv_type, _enchant_sei.mask_sub_class)

                        if _key not in enchants:
                            enchants[_key] = (_enchant, _enchant_sei)

        return [k + v for k, v in enchants.items()]

    def ids(self):
        return list(set(v[0] for v in self.get()))

class ExpectedStatModSet(DataSet):
    def _filter(self, **kwargs):
        mods = list()

        # grab all raid maps reverse sorted by expansion id
        maps = [
            m for m in sorted(self.db('Map').values(), key = lambda e: e.id_expansion, reverse = True)
                if m.instance_type == 2 # raid instance type
        ]

        # assume the latest expansion has the highest expansion id
        xpac = maps[0].id_expansion
        maps = [m for m in maps if m.id_expansion == xpac]

        # exclude The Dummy Dome and The Calibration Chamber (dummy raids used for testing on the PTR)
        # TODO: make this more elegant
        maps = [m for m in maps if m.id != 3105 and m.id != 3183]

        # assume the latest raid has the highest order index in JournalTierXInstance for the map's JournalInstan ce
        maps.sort(key = lambda e: e.child_ref('JournalInstance').child_refs('JournalTierXInstance')[0].order, reverse = True)
        map_id = maps[0].id

        # find all the difficulties for the map & m+
        content_ids = []
        dungeon_id = []

        for c in self.db('MapDifficulty').values():
            if c.id_parent == map_id:
                id_ct = c.id_content_tuning

                # check ConditionalContentTuning.db2 for fated redirects
                for cct in self.db('ConditionalContentTuning').values():
                    if cct.flag == 8 and cct.id_parent == id_ct:
                        id_ct = cct.id_content_tuning
                        break

                content_ids.append([id_ct, c.difficulty])

            # NOTE: so far M+ content tuning ID has always been 1279, but we calculate it out just in case
            # item context 16 is for M+ dungeons
            elif len(dungeon_id) == 0 and c.item_context == 16 and c.parent_record().id_expansion == xpac:
                dungeon_id = [c.id_content_tuning, c.difficulty]

        # find all mod_ids that match the content tuning ids
        mod_ids = []
        mod_d_ids = []

        for e in self.db('ContentTuningXExpected').values():
            for c in content_ids:
                if e.id_parent == c[0]:
                    mod_ids.append([e, c[1]])
                    break
            else:
                if e.id_parent == dungeon_id[0]:
                    mod_d_ids.append([e, dungeon_id[1]])

        # assume highest mythic plus season id is the current season
        season = max(max(e[0].id_mythic_plus_season_min, e[0].id_mythic_plus_season_max) for e in mod_d_ids)
        def in_bounds(e):
            min_season = e[0].id_mythic_plus_season_min or -math.inf
            max_season = e[0].id_mythic_plus_season_max or  math.inf
            return min_season <= season < max_season

        mod_ids += [e for e in mod_d_ids if in_bounds(e)]

        # fill in results
        for entry in self.db('ExpectedStatMod').values():
            for m in mod_ids:
                if entry.id == m[0].id_expected_stat_mod:
                    mods.append([entry, m[1]])

        return mods

    def ids(self, **kwargs):
        return list(set(v[0].id for v in self.get()))

class EmbellishmentSet(DataSet):
    def _filter(self, **kwargs):
        _data = []

        emb_mcrs = [
            e.id for e in self.db('ModifiedCraftingReagentSlot').values()
                if e.name == "Add Embellishment"
        ]

        emb_mcc = [
            e.id_modified_crafting_category for e in self.db('MCRSlotXMCRCategory').values()
                if e.id_parent in emb_mcrs
        ]

        emb_mcri = [
            e for e in self.db('ModifiedCraftingReagentItem').values()
                if e.id_modified_crafting_category in emb_mcc
        ]

        for mcri in emb_mcri:
            bonus_list = [
                b.ref('id_node').child_ref('ItemBonus') for b in mcri.ref('id_tree').children('ItemBonusTreeNode')
            ]

            if len(bonus_list) == 0:
                continue

            for bonus in bonus_list:
                if bonus.type == 23:
                    _name = mcri.child_refs('ItemSparse')[-1].name
                    _bonus_id = bonus.id_node
                    _effect_id = bonus.val_1
                    _spell_id = self.db('ItemEffect')[_effect_id].id_spell

                    _data.append([f'"{_name}"', _bonus_id, _effect_id, _spell_id])

        return _data

    def ids(self, **kwargs):
        return list(set(v[1] for v in self.get()))

class CharacterLoadoutSet(DataSet):
    def _filter(self, **kwargs):
        _data = []

        for cli in self.db('CharacterLoadoutItem').values():
            loadout = cli.ref('id_loadout')
            if loadout.purpose != 14:
                continue

            item = cli.ref('id_item')
            if item.classs == 2 or item.classs == 4:
                _data.append([cli, loadout])

        _data.sort(key = lambda e: (e[1].id_class, e[1].id, e[0].id_item ))

        return _data

    def ids(self, **kwargs):
        return (list(set(v[0].id for v in self.get())))

class TraitLoadoutSet(DataSet):
    def _filter(self, **kwargs):
        _data = []
        loadouts = {}

        for e in self.db('TraitTreeLoadout').values():
            loadouts[e.id_spec] = e.id

        for e in self.db('TraitTreeLoadoutEntry').values():
            if e.id_trait_tree_loadout in loadouts.values():
                _data.append(e)

        return _data

    def ids(self, **kwargs):
        return (list(set(v.id for v in self.get())))
