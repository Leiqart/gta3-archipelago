from dataclasses import dataclass

from Options import Choice, DeathLink, DefaultOnToggle, PerGameCommonOptions, StartInventoryPool, Toggle


class MissionOrder(Choice):
    """Ordered keeps each boss's story order; free lets any unlocked mission be played (not "random": YAML reserves that word)."""
    display_name = "Mission Order"
    option_ordered = 0
    option_free = 1
    default = 0


class IslandUnlocks(Choice):
    """Story opens Staunton Island with Last Requests and Shoreside Vale with A Drop in the Ocean, as in the game, and Last Requests closes the Portland missions not passed yet; items opens them with two Progressive Island items, Staunton Island first, and no mission opens or closes them."""
    display_name = "Island Unlocks"
    option_story = 0
    option_items = 1
    default = 0


class NeedMoney(Toggle):
    """On, Bomb Da Base: Act II asks for $100000 and The Exchange for $500000 as in the game; off, the mod lets both start without paying."""
    display_name = "Need Money"


class ArrestIsDeath(DefaultOnToggle):
    """With death_link on: being busted also sends a death to the other players, as it ends a mission like being wasted does."""
    display_name = "Arrest Is Death"


@dataclass
class GTA3Options(PerGameCommonOptions):
    mission_order: MissionOrder
    island_unlocks: IslandUnlocks
    need_money: NeedMoney
    death_link: DeathLink
    arrest_is_death: ArrestIsDeath
    # Archipelago's own: items the player starts with, taken out of the item pool; each one leaves a location that gets a filler item instead (get_filler_item_name).
    start_inventory_from_pool: StartInventoryPool
