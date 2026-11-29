from BaseClasses import Item, ItemClassification, Location, Region
from worlds.AutoWorld import World
from worlds.LauncherComponents import Component, Type, components, launch_subprocess
from .items import ISLAND_COPIES, ITEM_NAMED, ITEMS, MONEY, PROGRESSIVE_ISLAND, WEAPONS
from .missions import (ALL_MISSIONS, CONTACTS, GOAL_MISSION, ISLAND_OPENERS, MISSIONS, PORTLAND, SHORESIDE, STAUNTON,
                       Mission, closer_of, closes, contact_missions, mission_named, unlock_item_name)
from .options import GTA3Options, IslandUnlocks, MissionOrder


# Runs only when the player clicks the button, in a separate program; the client code is loaded only then.
def launch_client(*args: str) -> None:
    from .client import launch
    launch_subprocess(launch, name="GTA3Client", args=args)


# Adds the "GTA3 Client" button to the Archipelago Launcher.
components.append(Component("GTA3 Client", func=launch_client, component_type=Type.CLIENT))


class GTA3Item(Item):
    game = "Grand Theft Auto III"


class GTA3Location(Location):
    game = "Grand Theft Auto III"


# The event the logic uses for a mission that changes the story (it opens an island or closes missions): an event location reached with it, holding an event item of the same name.
def passed_event(mission: str) -> str:
    return f"{mission} Passed"


class GTA3World(World):
    """Grand Theft Auto III: finish missions to send checks, receive unlocks to play the next ones."""
    game = "Grand Theft Auto III"

    # Where Archipelago finds our options; self.options holds the values read from the player's YAML.
    options_dataclass = GTA3Options
    options: GTA3Options

    # Stable numbers shared by the server, the client and the mod, read from missions.py (the locations) and items.py (the items).
    location_name_to_id = {mission.name: mission.location_id for mission in ALL_MISSIONS}
    item_name_to_id = {item.name: item.id for item in ITEMS}

    # Builds one item, classified as items.py says: every unlock is used in a rule so it is progression, a weapon's license is useful, the money is filler.
    def create_item(self, name: str) -> GTA3Item:
        item = ITEM_NAMED[name]
        return GTA3Item(name, ItemClassification[item.classification], item.id, self.player)

    # The item Archipelago asks for when it needs one more of ours to fill a location (a starting item taken from the pool, item links, excluded locations):
    # money, the only filler, which the logic never needs. Without it, Archipelago would pick any of our items, an unlock most likely.
    def get_filler_item_name(self) -> str:
        return MONEY.name

    # True when the slot's islands are opened by Progressive Island items rather than by the story's missions.
    def island_items(self) -> bool:
        return self.options.island_unlocks == IslandUnlocks.option_items

    # The map: Menu leads to Portland, which leads to Staunton Island, which leads to Shoreside Vale, each passage opened as island_rule says.
    def create_regions(self) -> None:
        regions = {name: Region(name, self.player, self.multiworld) for name in ("Menu", PORTLAND, STAUNTON, SHORESIDE)}
        for mission in ALL_MISSIONS:
            region = regions[mission.island]
            region.locations.append(GTA3Location(self.player, mission.name, mission.location_id, region))
        # Each mission that opens an island (island_unlocks story) or closes others gets its event, in its own region and reached with it.
        openers = [] if self.island_items() else list(ISLAND_OPENERS.values())
        for name in dict.fromkeys([*openers, *closes(self.island_items())]):
            region = regions[mission_named(name).island]
            event = GTA3Location(self.player, passed_event(name), None, region)
            event.place_locked_item(GTA3Item(passed_event(name), ItemClassification.progression, None, self.player))
            event.access_rule = lambda state, name=name: state.can_reach(name, "Location", self.player)
            region.locations.append(event)
        self.multiworld.regions += regions.values()
        regions["Menu"].connect(regions[PORTLAND])
        regions[PORTLAND].connect(regions[STAUNTON], rule=self.island_rule(STAUNTON, 1))
        regions[STAUNTON].connect(regions[SHORESIDE], rule=self.island_rule(SHORESIDE, 2))

    # What opens an island: its opener's pass (island_unlocks story), or this many Progressive Island items (items), as the nth copy opens the nth island.
    def island_rule(self, island: str, copies: int):
        if self.island_items():
            return lambda state: state.has(PROGRESSIVE_ISLAND.name, self.player, copies)
        return lambda state: state.has(passed_event(ISLAND_OPENERS[island]), self.player)

    # One item per story mission but Give Me Liberty, which the intro starts: its unlock in free mode, its contact's progressive item in ordered mode; the Progressive Island items with island_unlocks items.
    # The weapons' licenses take the other locations as far as there is room, money what is left. Each location the player excludes holds only filler, so it takes
    # the place of a license, from the last one back: that weapon is then sold as in the game. Past the locations the unlocks leave, other games' filler has to fill them.
    def create_items(self) -> None:
        if self.options.mission_order == MissionOrder.option_free:
            names = [unlock_item_name(mission) for mission in MISSIONS if mission.unlock_id]
        else:
            names = [contact.progressive_item for contact in CONTACTS for _ in contact_missions(contact.name)]
        if self.island_items():
            names += [PROGRESSIVE_ISLAND.name] * ISLAND_COPIES
        excluded = len(self.options.exclude_locations.value)
        self.weapons = WEAPONS[:max(0, len(ALL_MISSIONS) - len(names) - excluded)]
        names += [weapon.name for weapon in self.weapons]
        names += [self.get_filler_item_name() for _ in range(len(ALL_MISSIONS) - len(names))]
        self.multiworld.itempool += [self.create_item(name) for name in names]

    # What the client needs of our slot: whether missions ask for their money (the logic counts no money either way), what opens the islands, the DeathLink settings,
    # and the weapons that are items in it, by their number in the game: the mod keeps the shops from selling those before their license.
    def fill_slot_data(self) -> dict:
        return {
            "need_money": bool(self.options.need_money),
            "island_unlocks": int(self.options.island_unlocks.value),
            "death_link": bool(self.options.death_link),
            "arrest_is_death": bool(self.options.arrest_is_death),
            "weapon_items": [weapon.values[0] for weapon in self.weapons],
        }

    # Each mission gets its rule; passing The Exchange, the end of the story, wins.
    def set_rules(self) -> None:
        for mission in ALL_MISSIONS:
            self.multiworld.get_location(mission.name, self.player).access_rule = self.mission_rule(mission)
        self.multiworld.completion_condition[self.player] = lambda state: state.can_reach(GOAL_MISSION, "Location", self.player)

    # A mission the story can close is reached by playing it, or by passing the mission that closes it: the client then checks it too.
    def mission_rule(self, mission: Mission):
        play = self.play_rule(mission)
        closer = closer_of(mission.name, self.island_items())
        if not closer:
            return play
        return lambda state: play(state) or state.has(passed_event(closer), self.player)

    # Playing a mission needs its unlock (free mode, where the mod starts any trigger), or its contact's progressive items up to its place and the missions whose pass starts its trigger (ordered mode); its island comes from its region.
    def play_rule(self, mission: Mission):
        requires = () if self.options.mission_order == MissionOrder.option_free else mission.requires
        if not mission.unlock_id:
            return lambda state: all(state.can_reach(name, "Location", self.player) for name in requires)
        if self.options.mission_order == MissionOrder.option_free:
            item, count = unlock_item_name(mission), 1
        else:
            contact = next(contact for contact in CONTACTS if contact.name == mission.contact)
            item, count = contact.progressive_item, contact_missions(contact.name).index(mission) + 1
        return lambda state: state.has(item, self.player, count) and all(state.can_reach(name, "Location", self.player) for name in requires)
