# m72host game patches.
#
# Executed inside the game's own Python 2.7 interpreter by the native runtime. The engine starts a
# fresh interpreter for every scene; src/app/game_patches.cpp hooks Py_InitializeEx and runs this
# right after each start, before any game script. The game's scripts and data files are never
# modified; these are in-memory wrappers only. Keep this file ASCII and Python 2.7.
#
# 1. Preamble. The game no longer stops on:
#      - the end-of-service / refund notice (ui 'refund_message'),
#      - the offline terms-of-use dialog (ui 'first_start', menu 's02'; treated as accepted),
#      - the "play with sound / headphones" card (ui 'first_start', menu 's06_01'). The opening
#        narration that follows the card (text 2201) is kept.
# 2. Fresh starts get the full game. The offline build gives the full game only to players who
#    carry an account snapshot from the online service ('os_data'). Anyone else is flagged as an
#    offline-only start (GAME_FLAG_GAME_START_OFFLINE): the opening then skips the demo battle
#    (quest 1000) with its introduction, battles 1001-1005 and the first summon, and ends in a
#    story-reader hub with no quest map. A fresh start in this launcher is no longer flagged, so it
#    plays the original opening (including its "skip the tutorial?" choice) and continues to the
#    quest map like the original game. Existing saves are not changed.
# 3. Save-slot info. Whenever the game saves, the player's name and rank are written to a small file
#    in the save area, which the launcher screen shows for that slot.
# 4. Bridge to the host's Settings menu: options (m72_options.txt) and commands (m72_command.txt ->
#    m72_result.txt) in the save area; commands are picked up from the per-frame mvge.sync().
# 5. Cheats: max all units / one unit (highest evolution and level, through the game's own evolve
#    and exp functions; not during battles). Infinite ST: stamina always reads full and is not spent.
# 6. No Random Gacha (test mode, on by default): the two summon banners become one with a free 10-pull
#    per completed main-story area (130) or event (counted from the save, minus pulls used): 3
#    summonable Megido the player does not own + 7 summonable orbs they do not own, random once they
#    own them all.
# 7. No Overleveling Bosses (Hard Mode, off by default): units above a quest's recommended level fight
#    at it, evolution capped to match (only the battle's copy of each unit).
# 8. Story Mode (Cheats, off by default): the game's own story reader ("read the story" hub: every
#    main-story chapter, no battles) instead of the game. The save is not changed. While it is off,
#    the quest map's story list has only what the player has reached (no read-ahead campaign).
# 9. Battles start on Manual: a new save's main-story battles are no longer preset to Full Auto.
# 10. Quicker screen changes: slow queries on the game's master database are answered from a cache
#     folder after the first time.
# 11. Power up everyone: a button in the power-up list gives every Megido the evolution materials it
#     can take now (owned, level high enough), one unit after another in the list's order.
# 12. Widescreen (test mode, off by default): with a landscape screen the game's own tablet layout
#     is used without its black side covers; story and menu backgrounds fade into black at their
#     sides, story characters wait for the story camera, popup dark layers cover the screen; quest
#     maps ask the host for a backdrop under their 3D scene (what the map leaves empty); the bottom
#     bands (footer, quest map panel) slope down onto the bottom of the screen at the sides.
# 13. Events in story order (Settings > Gameplay, off by default): the event list follows the main
#     story's timeline (from a community timeline sheet) and each event opens once the main-story
#     chapter it comes after is cleared; events the save has already started stay open.
# 14. Event prologues stay readable: an event's opening scene (played once, right after "start this
#     event?") can be read again in the event's story list as soon as it has been played.
# 15. Free Sopia shop (Settings > Cheats, off by default): the Sopia shop's items cost nothing (the
#     prices stay on show; the shop reads a full Sopia balance and the payment is skipped).
import sys
import __builtin__


def log(msg):
    try:
        sys.__stderr__.write('[m72 patch] ' + msg + '\n')
        sys.__stderr__.flush()
    except Exception:
        pass


def agree_without_dialog(iface):
    # Same result as pressing "agree" on the terms dialog, without showing it. The UI manager drops
    # a UI as soon as it has no menus on screen, so this one stays registered until the title scene
    # has read the answer (isEnd); after that it reports itself closed and is removed normally.
    seen = [False]
    orig_isEnd = iface.isEnd

    def isEnd(*args, **kwargs):
        seen[0] = True
        return orig_isEnd(*args, **kwargs)

    def waitClose():
        return seen[0]

    iface.end = True
    iface.isEnd = isEnd
    iface.waitClose = waitClose


def patch_ui_manager(mod):
    cls = getattr(mod, 'FieldUIManager', None)
    if cls is None:
        return False                      # still importing
    if getattr(cls, '_m72_patched', False):
        return True
    orig_setUp = cls.setUp

    def setUp(self, id, *args, **kwargs):
        try:
            if id == 'refund_message':
                log('skipped the end-of-service notice')
                return None               # the title scene then sees it as already closed
            if id == 'first_start':
                menu = kwargs.get('menuNo', args[0] if args else None)
                if menu == 's02':
                    iface = self.createUI(id=id, **kwargs)
                    if iface is not None:
                        agree_without_dialog(iface)
                        log('skipped the offline terms dialog')
                        return iface
                elif menu == 's06_01':
                    # The card normally hides itself after 4 s and opens this narration.
                    args = ()
                    kwargs['menuNo'] = 's05'
                    kwargs['textnum'] = 2201
                    kwargs['stay'] = True
                    log('skipped the headphones card')
        except Exception as e:
            log('setUp hook error: %r' % (e,))
        return orig_setUp(self, id, *args, **kwargs)

    cls.setUp = setUp
    cls._m72_patched = True

    # If the title scene opened the notice before these patches arrived, close it now.
    try:
        mgr = getattr(mod, 'g_fieldUiManager', None)
        iface = mgr.getUI('refund_message') if mgr is not None else None
        if iface is not None and not iface.end:
            iface.exitPopMenuFrame()
            from common_def import popBackCallback
            popBackCallback()
            iface.end = True
            log('closed the end-of-service notice')
    except Exception as e:
        log('refund close error: %r' % (e,))
    return True


def patch_user_data(mod):
    cls = getattr(mod, 'UserData', None)
    if cls is None:
        return False
    if getattr(cls, '_m72_patched', False):
        return True
    orig_initialize = cls.initialize
    orig_has_snapshot = cls.hasOfflineStartData

    # UserData.initialize() runs once for a fresh save; it is the only place that decides between
    # "full game" and "offline-only start", by asking hasOfflineStartData().
    def initialize(self, *args, **kwargs):
        self._m72_initializing = True
        try:
            return orig_initialize(self, *args, **kwargs)
        finally:
            self._m72_initializing = False

    def hasOfflineStartData(self, *args, **kwargs):
        if getattr(self, '_m72_initializing', False):
            if not orig_has_snapshot(self, *args, **kwargs):
                log('fresh start: full game (original opening, then the quest map)')
            return True
        return orig_has_snapshot(self, *args, **kwargs)

    orig_save = cls.save

    def save(self, *args, **kwargs):
        result = orig_save(self, *args, **kwargs)
        write_slot_info(self)
        return result

    # Infinite ST (Settings > Cheats): stamina always reads as at least full, so the header, the
    # "not enough ST" checks and quest starts all see a full gauge (useST then stores full minus
    # the cost, which reads as full again).
    orig_st_now = cls.getST_now

    def getST_now(self, *args, **kwargs):
        st = orig_st_now(self, *args, **kwargs)
        if option('infinite_st'):
            try:
                return max(st, self.getMaxST())
            except Exception:
                pass
        return st

    # ...and nothing is taken off the stored value either (so turning it off later leaves a sane
    # gauge), and a lost / withdrawn quest has no cost to refund.
    orig_use_st = cls.useST

    def useST(self, st_use, *args, **kwargs):
        return orig_use_st(self, 0 if option('infinite_st') else st_use, *args, **kwargs)

    orig_create_quest = cls.createQuestInfo

    def createQuestInfo(self, *args, **kwargs):
        rv = orig_create_quest(self, *args, **kwargs)
        try:
            if rv and option('infinite_st') and isinstance(getattr(self, 'quest_info', None), dict):
                self.quest_info['st_use'] = 0
        except Exception:
            pass
        return rv

    # Battles start on Manual (9): at the end of the opening the game presets main-story battles to
    # Full Auto; the player's own setting is kept instead (none yet on a new save = Manual).
    orig_first_start_end = cls.initialize_first_start_end

    def initialize_first_start_end(self, *args, **kwargs):
        return keep_auto_mode('bAutoMode', orig_first_start_end, self, *args, **kwargs)

    cls.initialize = initialize
    cls.hasOfflineStartData = hasOfflineStartData
    cls.initialize_first_start_end = initialize_first_start_end
    cls.save = save
    cls.getST_now = getST_now
    cls.useST = useST
    cls.createQuestInfo = createQuestInfo
    cls._m72_patched = True
    return True


SLOT_INFO = '/data/user/0/com.dena.a12021245/files/m72_slot.txt'
_slot_info = [None]


def write_slot_info(user_data):
    try:
        name = user_data.getUserName()
        if isinstance(name, unicode):
            name = name.encode('utf-8')
        name = str(name).replace('\n', ' ').replace('\r', ' ')
        info = 'name=%s\nrank=%d\n' % (name, int(user_data.getUserRank()))
        if info == _slot_info[0]:
            return
        f = open(SLOT_INFO, 'wb')
        try:
            f.write(info)
        finally:
            f.close()
        _slot_info[0] = info
    except Exception as e:
        log('slot info: %r' % (e,))


# ---- 4. Bridge to the host's Settings menu (src/app/game_bridge.*): small files in the save area.
FILES = '/data/user/0/com.dena.a12021245/files/'


def read_kv(name):
    out = {}
    try:
        f = open(FILES + name, 'rb')
        try:
            for line in f.read().split('\n'):
                k, sep, v = line.partition('=')
                if sep:
                    out[k.strip()] = v.strip()
        finally:
            f.close()
    except IOError:
        pass
    return out


def write_file(name, text):
    try:
        f = open(FILES + name, 'wb')
        try:
            f.write(text)
        finally:
            f.close()
    except Exception as e:
        log('write %s: %r' % (name, e))


_options = [None, 0]   # cached options, frame of the last read


def option(name, default=True):
    # Test-mode switches from the Settings menu; re-read about once a second.
    if _options[0] is None or _frame[0] - _options[1] >= 30:
        _options[0] = read_kv('m72_options.txt')
        _options[1] = _frame[0]
    v = _options[0].get(name)
    return default if v is None else v == '1'


COMMANDS = {'ping': lambda arg: 'pong'}   # name -> function(argument string) returning the answer text
_frame = [0]
_last_seq = [None]
_polling = [False]   # a scene change started from the poll calls mvge.sync() itself: no nested polls


def poll_commands():
    cmd = read_kv('m72_command.txt')
    try:
        seq = int(cmd.get('seq', '0'))
    except ValueError:
        return
    if _last_seq[0] is None:
        # Commands already answered (or sent before this interpreter started and answered) are skipped.
        done = read_kv('m72_result.txt')
        try:
            _last_seq[0] = int(done.get('seq', '0'))
        except ValueError:
            _last_seq[0] = 0
    if seq <= _last_seq[0]:
        return
    name, _, arg = cmd.get('cmd', '').partition(' ')
    fn = COMMANDS.get(name)
    if fn is None:
        text = 'Unknown command: %s' % name
    else:
        try:
            text = fn(arg)
        except Later:
            return   # e.g. during a battle: tried again on later frames
        except Exception as e:
            log('command %s failed: %r' % (name, e))
            text = 'Failed: %r' % (e,)
    _last_seq[0] = seq
    if isinstance(text, unicode):
        text = text.encode('utf-8')
    write_file('m72_result.txt', 'seq=%d\ntext=%s\n' % (seq, str(text).replace('\n', ' ')))
    log('command %d (%s): %s' % (seq, name, text))


def patch_mvge(mod):
    # Every scene's main loop calls mvge.sync() once per frame: commands are picked up there.
    sync = getattr(mod, 'sync', None)
    if sync is None:
        return False
    if getattr(sync, '_m72', False):
        return True
    orig_sync = sync

    def sync_hook(*args, **kwargs):
        try:
            ws_tick()   # before the frame is drawn: after the scene's own changes for it
        except Exception as e:
            log('widescreen: %r' % (e,))
        result = orig_sync(*args, **kwargs)
        _frame[0] += 1
        if _frame[0] % 15 == 0 and not result and not _polling[0]:
            _polling[0] = True
            try:
                poll_commands()
                story_switch()
            except Exception as e:
                log('poll error: %r' % (e,))
            finally:
                _polling[0] = False
        return result

    sync_hook._m72 = True
    mod.sync = sync_hook

    # Story Mode: the scene requests that lead to the base camp / quest map / story hub.
    orig_request = mod.requestNextScene

    def requestNextScene(uri, *args, **kwargs):
        try:
            uri = story_redirect(uri)
        except Exception as e:
            log('story mode redirect: %r' % (e,))
        return orig_request(uri, *args, **kwargs)

    mod.requestNextScene = requestNextScene
    install_sql_cache(mod)
    return True


# ---- 5. Cheats (Settings > Cheats): unit levels, through the game's own level-up / evolve functions.
def in_battle():
    return 'battle_action_manager' in sys.modules   # only loaded by battle scenes


def user_data_ready():
    um = sys.modules.get('user_data')
    ud = getattr(um, 'g_UserData', None) if um is not None else None
    if ud is None or not getattr(ud, 'character', None):
        return None
    return ud


def utf8(s):
    return s.encode('utf-8') if isinstance(s, unicode) else str(s)


def unit_name(cid):
    from database import getCharacterInfo
    name = utf8(getCharacterInfo(cid)['name'])
    return name + '\xef\xbc\x88Re\xef\xbc\x89' if cid >= 10000 else name   # Regenerate version: "(Re)"


def write_units(ud):
    from character_data import calcCharacterRarity, getCharacterLevelCap
    lines = []
    for cid in sorted(int(k) for k in ud.character.keys()):
        c = ud.getCharacter(cid)
        try:
            cap = getCharacterLevelCap(calcCharacterRarity(c))
            lines.append('%d\t%d\t%d\t%s' % (cid, int(ud.getCharacterLevel(cid)), int(cap), unit_name(cid).replace('\t', ' ')))
        except Exception as e:
            log('unit %d: %r' % (cid, e))
    write_file('m72_units.txt', '\n'.join(lines) + '\n')
    return len(lines)


def max_evolve(c):
    from character_data import (isExistNextEvolveLevel, addEvolveLevel, calcCharacterRarity, setCharaPresentState,
                                MAX_RARITY_NUM, MAX_PRESENT_NUM)
    from ui_home_character_common_param import getCharacterPresentList
    n = 0
    while n < 20 and calcCharacterRarity(c) < MAX_RARITY_NUM and isExistNextEvolveLevel(c):
        present = getCharacterPresentList(c)
        for i in xrange(MAX_PRESENT_NUM):
            if present[i] != 0:
                setCharaPresentState(c, i, True)   # as if the evolution materials were given
        if addEvolveLevel(c) is None:
            break
        n += 1
    if n:   # the last (limit break) stages normally need duplicates or Limistal items: count them as done
        need = 6 - int(c.get('overlap', 0))
        if need > c.get('limit_break_item_counter', 0):
            c['limit_break_item_counter'] = need
    return n


def max_level(c):
    from character_data import calcCharacterRarity, calcCharacterMaxLevelExp, addExp, XP_GAINED_BY_EXP_ITEM
    cap = calcCharacterMaxLevelExp(c['character_id'], calcCharacterRarity(c))
    if cap is not None and c['exp'] < cap:
        addExp(c, cap - c['exp'], XP_GAINED_BY_EXP_ITEM)
        return True
    return False


def max_units(ud, cids):
    changed = 0
    for cid in cids:
        c = ud.getCharacter(cid)
        if c is None:
            continue
        evolved = max_evolve(c)
        if max_level(c) or evolved:
            changed += 1
    if changed:
        try:
            from mission_def import MISSION_FIRST_CHARACTER_003, MISSION_EVENT_CHARACTER_002, MISSION_FIRST_CHARACTER_501
            for m in (MISSION_FIRST_CHARACTER_003, MISSION_EVENT_CHARACTER_002, MISSION_FIRST_CHARACTER_501):
                ud.checkMissionCount(m)   # evolution missions recount from the unit data
        except Exception as e:
            log('missions: %r' % (e,))
        try:
            from ui_field_util import clearStatusDataCache
            clearStatusDataCache(None)
        except Exception:
            pass
        ud.save(False, bUpload=False)
        try:   # refresh the power-up screen / footer badge if they are open
            from ui_manager import g_fieldUiManager
            ui = g_fieldUiManager.getUI('home_character')
            if ui is not None and getattr(ui, 'selectedChara', None) is not None:
                ui.changePowerupChara(ui.selectedChara['character_id'])
            menu = g_fieldUiManager.getUI('home_menu')
            if menu is not None:
                menu.updateBadge_Characer()
        except Exception as e:
            log('refresh: %r' % (e,))
    write_units(ud)
    return changed


class Later(Exception):
    """The command cannot run on this screen; it stays queued (e.g. during a battle)."""


def unit_command(fn):
    def run(arg):
        ud = user_data_ready()
        if ud is None or in_battle():
            raise Later()
        from common_def import GAME_FLAG_GAME_START, GAME_FLAG_TUTORIAL_CHARACTER_2
        if not ud.getGameFlag(GAME_FLAG_GAME_START) or not ud.getGameFlag(GAME_FLAG_TUTORIAL_CHARACTER_2):
            return 'Available after the power-up tutorial.'
        return fn(ud, arg)
    return run


def cmd_list_units(arg):
    ud = user_data_ready()
    if ud is None:
        raise Later()
    return '%d units' % write_units(ud)


def cmd_max_all(ud, arg):
    n = max_units(ud, ud.getAllCharacterId())
    return 'Every unit is at max evolution and level (%d changed).' % n if n else 'Every unit was already maxed.'


def cmd_max_unit(ud, arg):
    cid = int(arg)
    if ud.getCharacter(cid) is None:
        return 'That unit is not in your roster.'
    name = unit_name(cid)
    return ('%s is now at max evolution and Lv 80.' if max_units(ud, [cid]) else '%s was already maxed.') % name


COMMANDS['list_units'] = cmd_list_units
COMMANDS['max_all'] = unit_command(cmd_max_all)
COMMANDS['max_unit'] = unit_command(cmd_max_unit)


# ---- 6. No Random Gacha (Settings > Gameplay; a test mode, on by default): the two summon banners
# become one with a free 10-pull per completed main-story area (the numbered places on the quest map:
# 1 Rache forest ... 130, 8-12 of them per chapter) or event: 3 summonable Megido the player does
# not own (random ones once they own them all) + 7 summonable orbs they do not own (then random at
# the normal rates). The game's own pull code adds them, saves and plays the summon animation.
NRG_ID = 99001
NRG_KEY = 'm72_no_random'
NRG_NAME = 'No Random Gacha'
NRG_BANNERS = (18340, 18360)
NRG_STATE = 'm72_free_pulls.txt'   # used=N (pulls taken on this save)
_pool = [None]


def nrg_pool():
    # The two banners' Megido and orbs: [(item name, gk_item id, character / orb id, weight)]
    if _pool[0] is None:
        from database import runSql, GK_ITEM
        rows = runSql("SELECT name, value, weight, group_key FROM gk_gacha_itemset WHERE unique_key IN ('gacha_18340', 'gacha_18360')")
        megido, orbs, seen = [], [], set()
        for row in (rows or {}).itervalues():
            value = int(row['value'])
            if value in seen:
                continue
            seen.add(value)
            item = GK_ITEM(value)
            if not item:
                continue
            entry = (utf8(row['name']), value, int(item['item_id']), int(row['weight']))
            (megido if row['group_key'] == 'megido' else orbs).append(entry)
        _pool[0] = {'megido': sorted(megido, key=lambda e: e[2]), 'orbs': sorted(orbs, key=lambda e: e[2])}
    return _pool[0]


def rnd(n):
    import mvge
    return int(mvge.random()) % n if n > 0 else 0


def weighted(entries):
    total = sum(e[3] for e in entries)
    if total <= 0:
        return entries[rnd(len(entries))]
    r = rnd(total)
    for e in entries:
        r -= e[3]
        if r < 0:
            return e
    return entries[-1]


def pulls_used():
    try:
        return int(read_kv(NRG_STATE).get('used', '0'))
    except ValueError:
        return 0


_area_flags = [None]
_event_ends = [None]


def area_done_flags():
    # Main story: for each area, the flag its last normal-difficulty quest sets when first cleared (the
    # same flag that opens the next area; quest library states are not written in beginner mode).
    if _area_flags[0] is None:
        from database import runSql
        rows = runSql('SELECT l.type AS area, l.quest_id AS quest, i.on_cleared_gameflag_id AS flag '
                      'FROM gk_quest_list l JOIN gk_quest_info i ON i.id = l.quest_id '
                      'WHERE l.category = 1 AND l.difficulty = 1') or {}
        last = {}
        for r in rows.itervalues():
            area, quest, flag = int(r['area']), int(r['quest']), int(r['flag'] or 0)
            if flag > 0 and (area not in last or quest > last[area][0]):
                last[area] = (quest, flag)
        _area_flags[0] = [last[a][1] for a in sorted(last)]
    return _area_flags[0]


def event_end_quests():
    # {event id: [quest ids that end its story]}: gk_special_event_quest_map (one row per part, up to
    # five routes); events without one (all-battle events, a few specials) need all their quests.
    if _event_ends[0] is None:
        from database import runSql
        ends = {}
        for r in (runSql('SELECT field_id FROM gk_special_event_memorial_info') or {}).itervalues():
            ends[int(r['field_id'])] = []
        rows = runSql('SELECT event_id, story_end_quest_id, story_end_quest_id1, story_end_quest_id2, '
                      'story_end_quest_id3, story_end_quest_id4 FROM gk_special_event_quest_map') or {}
        for r in rows.itervalues():
            eid = int(r['event_id'])
            if eid in ends:
                ends[eid].extend(int(v) for k, v in r.items() if k != 'event_id' and v and int(v) > 0)
        for eid, qs in ends.items():
            if not qs:
                rows = runSql('SELECT quest_id FROM gk_quest_list WHERE category=%d' % eid) or {}
                ends[eid] = [int(r['quest_id']) for r in rows.itervalues()]
        _event_ends[0] = dict((k, v) for k, v in ends.items() if v)
    return _event_ends[0]


def completed_areas():
    from user_data import g_UserData
    return sum(1 for f in area_done_flags() if g_UserData.getGameFlag(f))


def completed_events():
    from user_data import g_UserData
    from common_def import QUEST_STATE_CLEAR
    return sum(1 for eid, quests in event_end_quests().items()
               if all(g_UserData.getSpecialEventQuestState(eid, q) >= QUEST_STATE_CLEAR for q in quests))


def pulls_earned():
    return completed_areas() + completed_events()


def pulls_left():
    return max(0, pulls_earned() - pulls_used())


def nrg_banner(after_pull):
    areas, events, used = completed_areas(), completed_events(), pulls_used()
    earned = areas + events
    left = max(0, earned - used)
    log('no random gacha: %d free 10-pulls earned (%d main-story areas + %d events), %d used' % (earned, areas, events, used))
    banner = {'id': NRG_ID, 'tab': 'usual', 'name': NRG_NAME, 'banner': 'DB_TEX_BNR_v001/banner_gacha01707',
              'infomation_detail_key': '', 'template_unique_key': '', 'bgm_name': ''}
    # Right after a pull with none left, no 10-pull at all (that also hides the result screen's "again").
    if left > 0 or not after_pull:
        banner['multi'] = {'type': 'multi', 'item_id': 131173, 'currency_id': 0, 'num': 10, 'product_id': NRG_ID,
                           'name': NRG_NAME, 'price': 0, 'button_mark': 10, 'omake_item_id': 0, 'omake_num': 0,
                           'button_text': 0, 'button_effect': False, 'item_set_names': NRG_KEY,
                           'rest_count': left, 'continue_id': NRG_ID, 'return_id': NRG_ID}
    return banner


def assets_ok(kind, ident):
    # The summon scene sends the player to the title screen if a result's files are missing.
    try:
        import mvge
        import now_loading
        lst = now_loading.downloadList_character([ident]) if kind == 'megido' else now_loading.downloadList_skillball_monster([ident])
        for d in lst or []:
            uri = mvge.getURIKeyword(d)
            d = uri if uri != '' else d
            if d.find('MEDIASERVER/') == 0:
                d = d.replace('MEDIASERVER/', '')
            if mvge.isNeedDLOffline(d):
                return False
    except Exception as e:
        log('asset check %s %d: %r' % (kind, ident, e))
    return True


def nrg_draw():
    from user_data import g_UserData
    pool = nrg_pool()
    owned = set(int(k) for k in g_UserData.character.keys())
    owned_orbs = set(int(v['skill_ball_id']) for v in g_UserData.skill_ball.itervalues())
    megido = [e for e in pool['megido'] if e[2] not in owned and assets_ok('megido', e[2])]
    orbs = [e for e in pool['orbs'] if e[2] not in owned_orbs and assets_ok('orb', e[2])]
    picks = []
    for _ in xrange(7):
        picks.append(orbs.pop(rnd(len(orbs))) if orbs else weighted(pool['orbs']))
    for _ in xrange(3):
        picks.append(megido.pop(rnd(len(megido))) if megido else pool['megido'][rnd(len(pool['megido']))])
    items = [{'item_name': e[0], 'item_value': e[1], 'item_count': 1, 'enable_mimic': True} for e in picks]
    write_file(NRG_STATE, 'used=%d\n' % (pulls_used() + 1))
    log('free 10-pull: Megido %s, orbs %s' % ([e[2] for e in picks[7:]], [e[2] for e in picks[:7]]))
    # purchaseGacha moves the 2nd result to the end for 10-pulls: pre-order so they show as drawn
    return [items[0], items[9]] + items[1:9]


_after_pull = [False]


def patch_gacha_ui(mod):
    cls = getattr(mod, 'FieldUI_Gacha', None)
    if cls is None:
        return False
    if getattr(cls, '_m72_patched', False):
        return True
    orig = cls.__dict__['getLotGacha']

    def getLotGacha(self, *args, **kwargs):
        rv = orig(self, *args, **kwargs)
        after = _after_pull[0]
        _after_pull[0] = False
        try:
            ids = [g.get('id') for g in (getattr(self, 'gachalist', None) or [])]
            # Only the regular summon screen (not the tutorial's starter summon or the ticket summons).
            if not option('no_random_gacha') or not any(i in NRG_BANNERS for i in ids):
                return rv
            self.gachalist = [nrg_banner(after)]
            self.product_selectable = None
            self.product_selectable2 = None
            self.ceiling_data = {}
            return True
        except Exception as e:
            log('no random gacha: %r' % (e,))
            return rv

    cls.getLotGacha = getLotGacha
    cls._m72_patched = True
    return True


def patch_network(mod):
    orig = getattr(mod, 'playgacha_Free_Multi', None)
    if orig is None:
        return False
    if getattr(orig, '_m72', False):
        return True

    def playgacha_Free_Multi(set_names, num, *args, **kwargs):
        if set_names == NRG_KEY:
            try:
                _after_pull[0] = True
                return nrg_draw()
            except Exception as e:
                log('free 10-pull failed: %r' % (e,))
                set_names, num = 'gacha_18360', 10   # never leave the summon screen without results
        return orig(set_names, num, *args, **kwargs)

    playgacha_Free_Multi._m72 = True
    mod.playgacha_Free_Multi = playgacha_Free_Multi
    return True


# ---- 7. No Overleveling Bosses (Hard Mode; Settings > Gameplay, off by default): in every quest with a
# recommended level (the quest popup's enemy Lv), units above it fight at that level, and their
# evolution is capped at the stage that level needs (e.g. Lv 50 -> the stage whose cap is 50). Orbs and
# premium gifts stay. Like the game's own level-limit quests, only the battle's copy of each unit
# changes; the saved units do not. Colosseum, replays, mock battles and the academy are not affected.
HARD_BATTLE_TYPES = (0, 1, 3, 5, 6, 8)   # dungeon, succession, tower, quest, interstellar, raid
_hard = [None]   # the recommended level while a quest battle's units are being set up


def hard_mode_level():
    from user_data import g_UserData
    from database import getQuestInfo
    qid = (getattr(g_UserData, 'quest_info', None) or {}).get('quest_id')
    info = getQuestInfo(qid) if qid else None
    level = int(info.get('recommended_level', -1)) if info else -1
    return level if level > 0 else None


def hard_cap(chara, level):
    import copy
    from database import getCharacterInfo, getCharacterExp
    from character_data import getCharacterLevelCap, MAX_PRESENT_NUM
    info = getCharacterInfo(chara['character_id'])
    if info is None:
        return chara
    chara = copy.deepcopy(chara)
    stage = 0   # the stage that level needs: the lowest whose level cap reaches it
    while stage < 14 and getCharacterLevelCap(info['rare'] + stage) < level:
        stage += 1
    changed = False
    if chara['evolve_level'] > stage:
        chara['evolve_level'] = stage
        chara['limit_evolve_chara'] = True   # shown like the game's own level limits
        changed = True
    cap_exp = getCharacterExp(min(level, getCharacterLevelCap(info['rare'] + chara['evolve_level'])), info['exp_type'])
    if chara['exp'] > cap_exp:
        chara['exp'] = cap_exp
        chara['limit_level_chara'] = True
        changed = True
    if changed:   # evolution materials given belong to the stage the unit was at
        for i in xrange(1, MAX_PRESENT_NUM + 1):
            chara['present_%d' % i] = 0
        log('hard mode: unit %d capped at Lv %d, evolution stage %d' % (chara['character_id'], level, chara['evolve_level']))
    return chara


def patch_battle_units(mod):
    cls = getattr(mod, 'BattleUnitManager', None)
    if cls is None or getattr(mod, 'getLimitLevelCharacterData', None) is None:
        return False
    if getattr(cls, '_m72_patched', False):
        return True
    orig_load_pre = cls.__dict__['load_pre']
    orig_limit_info = mod.getQuestLimitLevelInfo
    orig_limit_data = mod.getLimitLevelCharacterData

    def load_pre(self, battle_type, *args, **kwargs):
        _hard[0] = None
        try:
            if option('hard_mode', False) and battle_type in HARD_BATTLE_TYPES:
                _hard[0] = hard_mode_level()
                if _hard[0]:
                    log('hard mode: units above Lv %d are capped for this battle' % _hard[0])
        except Exception as e:
            log('hard mode: %r' % (e,))
        try:
            return orig_load_pre(self, battle_type, *args, **kwargs)
        finally:
            _hard[0] = None

    def getQuestLimitLevelInfo(*args, **kwargs):
        native = orig_limit_info(*args, **kwargs)
        if _hard[0]:   # truthy, so the unit setup applies it (on top of a quest's own limit)
            return {'_m72_hard': _hard[0], '_native': native, 'evolve_level': -1, 'level': _hard[0]}
        return native

    def getLimitLevelCharacterData(character_data, limit_level_info, *args, **kwargs):
        if isinstance(limit_level_info, dict) and limit_level_info.get('_m72_hard'):
            native = limit_level_info.get('_native')
            if native:
                character_data = orig_limit_data(character_data, native, *args, **kwargs)
            try:
                return hard_cap(character_data, limit_level_info['_m72_hard'])
            except Exception as e:
                log('hard mode cap: %r' % (e,))
                return character_data
        return orig_limit_data(character_data, limit_level_info, *args, **kwargs)

    cls.load_pre = load_pre
    mod.getQuestLimitLevelInfo = getQuestLimitLevelInfo
    mod.getLimitLevelCharacterData = getLimitLevelCharacterData
    cls._m72_patched = True
    return True


# ---- 8. Story Mode (Settings > Cheats, off by default): the game's own story reader. The offline build
# gives it to players who start without an account snapshot from the online service: a hub ("read the
# story", BGM, options, terms) with every main-story chapter unlocked, and no battles. With
# Story Mode on, the game treats the save as story-only (common_def.isOfflineOnly): the title screen, the
# base camp and the quest map lead to that hub, and a new game's opening skips its battles. Nothing is
# written to the save for it (the end of the opening reads the save's own flag, so a new game still gets
# its starting units): turned off, the game goes back to the base camp (or the quest map before the base
# camp opens). Saves that are story-only by their own flag stay in the hub.
# Reading ahead is part of Story Mode too: the offline build runs a "story open" campaign that unlocks
# every main-story chapter in the quest map's own "read the story" list (badge "now open"). Without Story
# Mode that list shows only what the player has reached, like the original game outside the campaign.
STORY_HUB ='app-script://SERVER/DBGK011/scene_basecamp_offline_only.scrp'
HUB_SCENES = ('scene_basecamp.scrp', 'quest_main.scrp', 'scene_basecamp_offline_only.scrp')


def story_mode():
    return option('story_mode', False)


def patch_common_def(mod):
    orig = getattr(mod, 'isOfflineOnly', None)
    if orig is None:
        return False                      # still importing
    if getattr(orig, '_m72', False):
        return True

    def isOfflineOnly(*args, **kwargs):
        return orig(*args, **kwargs) or story_mode()

    isOfflineOnly._m72 = True
    mod.isOfflineOnly = isOfflineOnly
    return True


def patch_database(mod):
    events = patch_event_order(mod)       # 13
    orig = getattr(mod, 'GK_STORY_OPEN_CAMPAIGN_CHAPTER', None)
    if orig is None:
        return False                      # still importing
    if getattr(orig, '_m72', False):
        return events

    def GK_STORY_OPEN_CAMPAIGN_CHAPTER(*args, **kwargs):
        # the main-story chapters opened ahead of the player's progress: none unless Story Mode is on
        return orig(*args, **kwargs) if story_mode() else set()

    GK_STORY_OPEN_CAMPAIGN_CHAPTER._m72 = True
    mod.GK_STORY_OPEN_CAMPAIGN_CHAPTER = GK_STORY_OPEN_CAMPAIGN_CHAPTER
    return events


def story_state():
    # 'opening' (not started yet), 'own' (story-only by the save's own flag), 'game' (a full save), or None.
    um = sys.modules.get('user_data')
    ud = getattr(um, 'g_UserData', None) if um is not None else None
    if ud is None:
        return None
    from common_def import GAME_FLAG_GAME_START, GAME_FLAG_GAME_START_OFFLINE
    if ud.getGameFlag(GAME_FLAG_GAME_START_OFFLINE):
        return 'own'
    return 'game' if ud.getGameFlag(GAME_FLAG_GAME_START) else 'opening'


def normal_home():
    # Where the title screen sends a full save: the quest map until the base camp opens, then the base camp.
    from common_def import isOpen_Ajit
    if not isOpen_Ajit():
        return 'app-script://SERVER/DBGK011/quest_main.scrp?category=1'
    return 'app-script://SERVER/DBGK011/scene_basecamp.scrp?login=1&point=13'


def story_redirect(uri):
    if not isinstance(uri, basestring):
        return uri
    name = uri.split('?', 1)[0].rsplit('/', 1)[-1]
    if name not in HUB_SCENES or story_state() != 'game':
        return uri
    if story_mode():
        if name != 'scene_basecamp_offline_only.scrp':
            log('story mode: %s -> the story hub' % name)
            return STORY_HUB
    elif name == 'scene_basecamp_offline_only.scrp':
        target = normal_home()
        log('story mode off: the story hub -> %s' % target.rsplit('/', 1)[-1])
        return target
    return uri


# Screens Story Mode may leave at once: (main UI, its pop-up frames when nothing is open, UIs it always has).
IDLE_SCREENS = (('basecamp', 0, ()),
                ('quest_field_main_field', 1, ('quest_field_symbol_select_main',)))   # the main quest map
COMMON_UIS = ('home_menu', 'home_user_status', 'touch_effect')   # header, footer, touch effect


def field_idle(mgr):
    # The base camp / main quest map with nothing open on it (the UI manager drops closed UIs).
    for main_id, pops, others in IDLE_SCREENS:
        ui = mgr.getUI(main_id)
        if ui is None:
            continue
        menus = getattr(ui, 'menuList', None) or {}
        if len(menus.get('pop') or ()) > pops or menus.get('hide'):
            return False
        allowed = (main_id,) + COMMON_UIS + others
        return all(k in allowed for k in mgr.list.keys())
    return False


def story_switch():
    # Changes the scene at once when Story Mode is switched while the player is in the story hub, the base
    # camp or the main quest map with nothing open; anywhere else the next trip to one of them does it.
    if in_battle() or story_state() != 'game':
        return
    um = sys.modules.get('ui_manager')
    mgr = getattr(um, 'g_fieldUiManager', None) if um is not None else None
    if mgr is None:
        return
    on = story_mode()
    hub = mgr.getUI('basecamp_offline_only')
    if hub is not None:
        if on or hub.isOpenMenu(checkpop=True):
            return
        target = normal_home()
    elif on and field_idle(mgr):
        target = STORY_HUB
    else:
        return
    log('story mode %s: changing scene' % ('on' if on else 'off'))
    from field_command import command_requestNextScene
    command_requestNextScene(target, pushBackScene=False)


# ---- 9. Battles start on Manual. The game remembers Manual / Auto / Full Auto per kind of quest
# (temp_battle_data: 'bAutoMode' = main story, 'bAutoMode_sub', ...). Two places set the main story to
# Full Auto without the player choosing it: the end of the opening (UserData.initialize_first_start_end)
# and the opening's demo battle (quest 1000), which always runs on Full Auto and, like every battle,
# stores its mode when it ends (also when replayed from the library). Neither changes the stored mode
# now. Saves that already store Full Auto keep it; one tap on the Auto button changes it for good.
AUTO_DATA = 'temp_battle_data'


def keep_auto_mode(key, fn, *args, **kwargs):
    # Runs fn(*args, **kwargs), then puts the stored mode for `key` back as it was (unset = Manual).
    import mvge
    try:
        before = mvge.getPersistentData(AUTO_DATA, prefix='tmp_').get(key)
    except Exception as e:
        log('auto mode: %r' % (e,))
        return fn(*args, **kwargs)
    rv = fn(*args, **kwargs)
    try:
        data = mvge.getPersistentData(AUTO_DATA, prefix='tmp_')
        if data.get(key) != before:
            if before is None:
                data.pop(key, None)
            else:
                data[key] = before
            mvge.savePersistentData(AUTO_DATA, data, prefix='tmp_')
            log('auto mode: %s kept at %s, not Full Auto' % (key, 'Manual' if before is None else before))
    except Exception as e:
        log('auto mode: %r' % (e,))
    return rv


def patch_battle_main(mod):
    # The battle scene runs battle_main.py as its __main__ script, so the battle in progress uses the
    # BattleMain of '__main__'; other modules importing battle_main get a second copy of the class.
    cls = getattr(mod, 'BattleMain', None)
    if cls is None or not hasattr(cls, 'saveTempBattleData'):
        return False                      # still importing, or not the battle scene
    if getattr(cls, '_m72_patched', False):
        return True
    orig_save_temp = cls.saveTempBattleData

    def saveTempBattleData(self, *args, **kwargs):
        key = None
        try:
            if self.getFullAutoFlag():   # a battle the game always runs on Full Auto (the demo battle)
                from user_data import g_UserData
                key = g_UserData.getQuestBattleAutoModeKey(self._m_questID, self.getKinnikiMapID())
        except Exception as e:
            log('auto mode: %r' % (e,))
        if key is None:
            return orig_save_temp(self, *args, **kwargs)
        return keep_auto_mode(key, orig_save_temp, self, *args, **kwargs)

    cls.saveTempBattleData = saveTempBattleData
    cls._m72_patched = True
    return True


# ---- 10. Quicker screen changes. Every screen asks the game's master database (read-only, in the APK)
# the same questions again: a new screen is a new interpreter, which forgets the game's own caches, and
# the slow questions add up (the item list alone takes ~0.1 s). The answer to a query that took longer
# than SQL_SLOW is kept in a cache folder (/m72cache = <home>/cache/sql_<database id>/, src/main.cpp)
# and read from there from then on, by any screen and in later runs; a different copy of the database
# gets its own folder. Only SELECTs on the master database are cached, only plain data (marshal), and a
# cache file that does not read back exactly is ignored: the query runs as before.
SQL_DIR = '/m72cache/'
SQL_MASTER = 'MEDIASERVER/GKDB_offline/gk_param_editor'
SQL_SLOW = 0.002          # seconds
SQL_FORMAT = 1
_sql = {'index': None, 'off': False}


def sql_index():
    # The keys of the stored answers (index.txt, one per line), read once per interpreter.
    if _sql['index'] is None:
        keys = set()
        try:
            f = open(SQL_DIR + 'index.txt', 'rb')
            try:
                keys.update(f.read().split())
            finally:
                f.close()
        except IOError:
            pass
        _sql['index'] = keys
    return _sql['index']


def sql_key(id, sql):
    s = sql.encode('utf-8') if isinstance(sql, unicode) else sql
    return '%s_%016x_%x' % (id, hash(s) & 0xffffffffffffffff, len(s))


def sql_load(key, sql):
    import marshal
    f = open(SQL_DIR + key + '.bin', 'rb')
    try:
        fmt, stored, rows = marshal.loads(f.read())
    finally:
        f.close()
    if fmt != SQL_FORMAT or stored != sql:
        raise ValueError('different query')
    return rows


def sql_store(key, sql, rows):
    import marshal
    try:
        data = marshal.dumps((SQL_FORMAT, sql, rows))
        if marshal.loads(data)[2] != rows:
            return                        # does not come back the same (not plain data)
    except ValueError:
        return
    f = open(SQL_DIR + key + '.bin', 'wb')
    try:
        f.write(data)
    finally:
        f.close()
    f = open(SQL_DIR + 'index.txt', 'ab')
    try:
        f.write(key + '\n')
    finally:
        f.close()
    sql_index().add(key)


class CachedDatabase(object):
    # Stands in for the master database: runsql() answers from the cache when it can.
    def __init__(self, db, id):
        self._m72_db = db
        self._m72_id = id

    def __getattr__(self, name):
        return getattr(self._m72_db, name)

    def runsql(self, sql, *args, **kwargs):
        if (args or kwargs or _sql['off'] or not isinstance(sql, basestring)
                or sql.lstrip()[:6].upper() != 'SELECT'):
            return self._m72_db.runsql(sql, *args, **kwargs)
        key = sql_key(self._m72_id, sql)
        if key in sql_index():
            try:
                return sql_load(key, sql)
            except Exception as e:
                log('sql cache: %s not used (%r)' % (key, e))
                sql_index().discard(key)
        import time
        t0 = time.time()
        rows = self._m72_db.runsql(sql)
        if time.time() - t0 >= SQL_SLOW:
            try:
                sql_store(key, sql, rows)
            except Exception as e:
                log('sql cache: %r' % (e,))
                _sql['off'] = True        # e.g. no cache folder: no more tries in this interpreter
        return rows


def install_sql_cache(mvge):
    orig = getattr(mvge, 'getSQLDatabase', None)
    if orig is None or getattr(orig, '_m72', False):
        return
    if getattr(sys.flags, 'hash_randomization', 0):
        log('sql cache: off (hash randomization)')
        return

    def getSQLDatabase(*args, **kwargs):
        db = orig(*args, **kwargs)
        if len(args) == 2 and not kwargs and args[1] == SQL_MASTER and db is not None:
            return CachedDatabase(db, args[0])
        return db

    getSQLDatabase._m72 = True
    mvge.getSQLDatabase = getSQLDatabase


# ---- 11. "Zen'in kyouka" (power up everyone): a button in the power-up list (footer > kyouka, Megido tab,
# between the sort button and the top-right one). It gives every Megido, one after another in the
# list's order (its sort and filter as set, then any units the filter hides), the evolution materials
# it can take right now, as if the player dragged each one onto the unit on its power-up screen: only
# materials they own (nothing is crafted), only to units whose level is high enough, and a 6-star
# unit's limit-break materials only once its power-up screen offers them. A dialog first says how many
# materials go to how many Megido, a second one what was given. Evolving stays up to the player.
# The button is a second copy of the list's own header layout with all but its top-right button
# hidden, moved into the gap and scaled to fit. Not on the other tabs, nor during the power-up tutorial.
KY_LABEL = '\xe5\x85\xa8\xe5\x93\xa1\xe5\xbc\xb7\xe5\x8c\x96'                    # "power up everyone"
KY_ASK = ('\xe7\xb4\xa0\xe6\x9d\x90{0}\xe5\x80\x8b\xe3\x82\x92{1}\xe4\xbd\x93\xe3\x81\xae\xe3\x83\xa1\xe3\x82\xae\xe3\x83\x89\xe3\x81\xab\xe6\xb8\xa1\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\n'
          '\xe3\x82\x88\xe3\x82\x8d\xe3\x81\x97\xe3\x81\x84\xe3\x81\xa7\xe3\x81\x99\xe3\x81\x8b\xef\xbc\x9f')   # "give N materials to M Megido. OK?"
KY_DONE = '{0}\xe4\xbd\x93\xe3\x81\xae\xe3\x83\xa1\xe3\x82\xae\xe3\x83\x89\xe3\x81\xab\xe7\xb4\xa0\xe6\x9d\x90\xe3\x82\x92{1}\xe5\x80\x8b\xe6\xb8\xa1\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82'
KY_NONE = '\xe4\xbb\x8a\xe6\xb8\xa1\xe3\x81\x9b\xe3\x82\x8b\xe7\xb4\xa0\xe6\x9d\x90\xe3\x81\xaf\xe3\x81\x82\xe3\x82\x8a\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82'   # "nothing to give now"
KY_VER = 'm72all'      # our frame: a second copy of the list's header layout with only its top-right button
KY_KEEP = ('charaPutop2', 'charaPutop2_adjust', 'charaPutop2_adjust_btn0', 'charaPutop2_adjust_btn0_txt0')
KY_POS = (0.318, 2.405)   # in the gap between the sort button and the top-right one (layout units),
KY_SCALE = 0.72           # scaled down to fit it
KY_Z = 300.2           # just in front of the list's header (300); further back would draw it smaller


def ky_feed(ud, order, give):
    """Gives (or with give=False counts) the materials the units in order can take: (materials, units)."""
    from character_data import MAX_PRESENT_NUM, getLimitBreakStatus, setCharaPresentState
    from ui_home_character_common_param import (getCharacterPresentList, getPresentState, FIXED_PRESENT_ID,
                                                POWER_UP_PRESENT_STATE_GIFT, PRESENT_KPI_CHANGE_BY_TOKEN)
    from common_def import ITEM_TYPE_PRESENT
    stock = {}
    total, units = 0, 0
    for cid in order:
        c = ud.getCharacter(cid)
        if c is None:
            continue
        if c['evolve_level'] > 9:   # 6 stars: the next limit break's materials, once the game shows them
            st = getLimitBreakStatus(c)
            if not st or not st['show_present_button']:
                continue
        plist = getCharacterPresentList(c)
        n = 0
        for i in xrange(MAX_PRESENT_NUM):
            pid = plist[i]
            if pid in (FIXED_PRESENT_ID.NO_NEED, FIXED_PRESENT_ID.LOCKED):
                continue
            # The power-up screen's own test: not given yet, owned, the unit's level high enough.
            if getPresentState(c, i, pid, check_megido_quest=False) != POWER_UP_PRESENT_STATE_GIFT:
                continue
            if give:
                setCharaPresentState(c, i, True)
                ud.addItem(ITEM_TYPE_PRESENT, pid, -1, change_by=PRESENT_KPI_CHANGE_BY_TOKEN)
            else:
                left = stock.setdefault(pid, ud.getItemNum(ITEM_TYPE_PRESENT, pid))
                if left <= 0:
                    continue
                stock[pid] = left - 1
            n += 1
        if n:
            total += n
            units += 1
    return total, units


def ky_order(ui, ud):
    """The list's order (sort and filter as set), then the units a filter hides."""
    order = []
    try:
        order = [c['character_id'] for c in (ui.menuActive.getSortedCharaList() or [])]
    except Exception:
        pass
    seen = set(order)
    return order + sorted(cid for cid in ud.character.keys() if cid not in seen)


def ky_refresh(ui):
    from present_data import PresentData
    from ui_field_util import clearStatusDataCache
    from ui_manager import g_fieldUiManager
    PresentData().setup()              # forgets its per-material states
    clearStatusDataCache(None)
    try:
        from ui_powerup_list import LIST_MODE_POWERUP
        if ui.activeMenuId == LIST_MODE_POWERUP:
            m = ui.menuActive
            m._PowerupListChara__setSortData()   # fresh copies of the units, same sort / filter
            m.setupList()
    except Exception as e:
        log('kyouka all: list refresh: %r' % (e,))
    try:
        menu = g_fieldUiManager.getUI('home_menu')
        if menu is not None:
            menu.updateBadge_Characer()
        ui._m72_ky_unit_screen = True   # a unit's power-up screen under the list: refreshed when it closes
    except Exception as e:
        log('kyouka all: refresh: %r' % (e,))


def ky_give(ui):
    from user_data import g_UserData
    total, units = ky_feed(g_UserData, ky_order(ui, g_UserData), True)
    if total:
        g_UserData.save(False, bUpload=False)
        ky_refresh(ui)
    log('kyouka all: gave %d materials to %d units' % (total, units))
    return total, units


def ky_popup(ui, ask, text, on_yes=None):
    from ui_popup import BUTTON_TYPE_OK, BUTTON_TYPE_YES_NO, YES_BUTTON
    pop = ui._m72_ky_pop
    pop.setParentMenu(ui)
    pop.open(BUTTON_TYPE_YES_NO if ask else BUTTON_TYPE_OK, KY_LABEL, text)
    pop.setClosedCallback(None)
    pop.setDepth(ui.DEPTH['popup'])
    if on_yes is not None:
        pop.setButtonCallback(YES_BUTTON, lambda *a: on_yes())
    return pop


def ky_pressed(ui, name, id, param, action):
    from CommonMenu2 import TOUCH_EVENT_RELEASE
    if action != TOUCH_EVENT_RELEASE or not ui.menuBase.isShow() or not ui.isClosePopup():
        return
    from user_data import g_UserData
    from SoundManager import playSE, SE_OK
    playSE(SE_OK)
    total, units = ky_feed(g_UserData, ky_order(ui, g_UserData), False)
    if not total:
        ky_popup(ui, False, KY_NONE)
        return
    done = []

    def yes():
        done.append(ky_give(ui))

    def closed():
        if done:
            from SoundManager import playSE as se
            se('se113')            # the power-up screen's "material set" sound
            ky_popup(ui, False, KY_DONE.format(done[0][1], done[0][0]))
            del done[:]

    ky_popup(ui, True, KY_ASK.format(total, units), yes).setClosedCallback(closed)


def ky_show(ui, list_type):
    m = ui.activeMenu(KY_VER)
    if m is None:
        return
    from ui_powerup_list import LIST_MODE_POWERUP
    on = list_type == LIST_MODE_POWERUP
    m.setVisible('charaPutop2_adjust_btn0', on, recursive=True)
    m.setEnable('charaPutop2_adjust_btn0', on, recursive=True, setColor=False)


def ky_add_button(ui):
    from ui_home_character_common_param import CHARACTER_LIST_TUTORIAL_TYPE_NONE
    if ui.tutorialState != CHARACTER_LIST_TUTORIAL_TYPE_NONE:
        return
    from field_def import FIELD_UI_POPUP3
    import vmath
    ui._m72_ky_pop = ui.createPopup(FIELD_UI_POPUP3)
    info = {KY_VER: ('DB_UI/charaPutop2', ['charaPutop2'])}
    ui.addMenuFrame(ui.eMENU_UI, info, z={'charaPutop2': KY_Z}, exit=False)
    m = ui.activeMenu(KY_VER)
    fig = m.figure
    for i in xrange(fig.getJointsNameNum()):
        j = fig.getJointNameByIndex(i)
        if j not in KY_KEEP and j != 'anm':
            m.setVisible(j, False)
            m.setEnable(j, False, setColor=False)
    b = 'charaPutop2_adjust_btn0'
    p = fig.getLocalPosition(b)
    fig.setLocalPosition(b, vmath.vec3(KY_POS[0], KY_POS[1], p.getZ()))
    fig.setLocalScale(b, vmath.vec3(KY_SCALE, KY_SCALE, 1.0))
    m.setText(b + '_txt0', KY_LABEL)
    m.setCallback(b, lambda *a: ky_pressed(ui, *a), 0, 0)
    ui.setAnim_Entry(m.id, m.figure)
    ky_show(ui, ui.activeMenuId)


def patch_powerup_list(mod):
    cls = getattr(mod, 'PowerupList', None)
    if cls is None:
        return False
    if getattr(cls, '_m72_patched', False):
        return True
    orig_setUp, orig_bottom, orig_close = cls.setUp, cls._PowerupList__setupBottomButton, cls.close

    def setUp(self, *args, **kwargs):
        rv = orig_setUp(self, *args, **kwargs)
        try:
            ky_add_button(self)
        except Exception as e:
            log('kyouka all: button: %r' % (e,))
        return rv

    def setupBottomButton(self, list_type, *args, **kwargs):
        rv = orig_bottom(self, list_type, *args, **kwargs)
        try:
            ky_show(self, list_type)
        except Exception as e:
            log('kyouka all: show: %r' % (e,))
        return rv

    def close(self, *args, **kwargs):
        closing = not self.item_exchange_popup.do_not_close_parent_menu   # else close() does nothing
        try:
            m = self.activeMenu(KY_VER)
            if m is not None and closing:
                self.setAnim_Exit(m.id, m.figure)
        except Exception as e:
            log('kyouka all: close: %r' % (e,))
        rv = orig_close(self, *args, **kwargs)
        if closing and getattr(self, '_m72_ky_unit_screen', False):
            self._m72_ky_unit_screen = False
            try:
                from ui_manager import g_fieldUiManager
                hc = g_fieldUiManager.getUI('home_character')
                if hc is not None and getattr(hc, 'selectedChara', None) is not None:
                    hc.changePowerupChara(hc.selectedChara['character_id'])
            except Exception as e:
                log('kyouka all: unit screen: %r' % (e,))
        return rv

    cls.setUp = setUp
    cls._PowerupList__setupBottomButton = setupBottomButton
    cls.close = close
    cls._m72_patched = True
    return True


# ---- 12. Widescreen (Settings > Gameplay, a test mode, off by default). The host gives the game a
# landscape screen the shape of the window instead of the portrait one. The game has its own layout
# for screens wider than tall (uiutl.isFakeLandscape, as on a tablet): its menus in a 3:4 column in
# the middle, the 3D cameras and the UI camera as wide as the screen, and two black sprites over
# everything outside the column. Those sprites are dropped, so 3D scenes show what is beside it.
# Story scenes: the background (a 4:1 panorama the story's camera pans over) fades into black at its
# edges, and characters show only once the story's camera reaches them (when some of them would be in
# the portrait view), fading in over a short distance; the game's own fades still apply.
# Menus: a full-screen 2D background (a joint named like "bg", as tall as the screen) is shown whole,
# its left and right edges fading into black and black beyond them; the dark layer behind popups
# ("black" planes) covers the whole screen; the wish list drawer sits at the screen's right edge
# instead of the column's (its closed body was parked just outside the column).
# Bottom bands (the footer, the quest maps' area panel): they end just outside the column, curling up
# to a straight side. The host carries them on instead (curving down onto the bottom of the screen,
# in their own colours, over their ends); the patch sends where they are.
WS_SIDES = ('sprite_ScreenOut_L', 'sprite_ScreenOut_R')
WS_FADE_N = 24        # strips per faded edge (black, more transparent towards the picture)
WS_FADE_SIDE = 1.2    # UI units (1 unit = calcScreenScale() design pixels, about 225)
WS_FADE_BOTTOM = 0.7
WS_CHR_BODY = 0.6     # share of a character picture's half width that counts (the rest is padding)
WS_CHR_RAMP = 0.35    # fade-in distance (UI units) as the camera reaches a character
WS_HIDDEN = 0.000123  # the alpha a hidden character gets (not 0: the game's own 0 stays visible to us)
WS_MENU_FADE = 1.0    # menu backgrounds: fade width (outside the column when there is room,
WS_MENU_FADE_MIN = 0.3  # else this much over the background's edge)
_ws_on = [None]
_ws_mgr = [None]
_ws_geo = {}
_ws_menu = {}
_ws_err = [None]
_ws_fill = [None]


def widescreen():
    if _ws_on[0] is None:
        try:
            import uiutl
            _ws_on[0] = bool(uiutl.isFakeLandscape())
        except Exception:
            return False
    return _ws_on[0]


def ws_geo():
    # Screen sizes in UI units (1 unit = calcScreenScale() design pixels): half the screen's width,
    # half the 3:4 column's, half the portrait view's, the screen's height.
    g = _ws_geo
    if not g:
        import mvge
        import uiutl
        scl = uiutl.calcScreenScale()
        g['half'] = mvge.getVirtualScreenWidth() / 2.0 / scl
        g['col'] = uiutl.getVirtualScreenWidth_FakeLandscape() / 2.0 / scl
        g['portrait'] = mvge.getVirtualScreenHeight() * 9.0 / 16.0 / 2.0 / scl
        g['h'] = mvge.getVirtualScreenHeight() / scl
    return g


def ws_drop_sides(mgr):
    import mvge
    import vmath
    sc = mgr.getNowLoadingShowcase()
    for name in WS_SIDES:
        s = mvge.getSprite(name, 1.0, 1.0)
        s.setPosition(vmath.vec3(0.0, 100000.0, 1000.0))
        sc.removeFigure(s)
    log('widescreen: side covers removed')


def ws_strips(sc, name, w, h):
    # A black gradient made of WS_FADE_N sprites; strip 0 (the outermost) is opaque.
    import mvge
    import vmath
    out = []
    for i in range(WS_FADE_N):
        t = 1.0 - (i + 0.5) / WS_FADE_N
        a = t * t * (3.0 - 2.0 * t)
        s = mvge.getSprite('m72_ws_%s_%d' % (name, i), w=w, h=h, AlphaValue=a, BlendEnable=True)
        s.setDiffuseColor(vmath.vec3(0.0))
        s.setAlpha(a)
        sc.setFigure(s)
        out.append(s)
    return out


def ws_story_bg(ui, st):
    # Fades follow the background as the story's camera pans it.
    import vmath
    fig = ui.figurelist['bg']['figure']
    p = fig.getLocalPosition('eventBg')
    q = fig.getLocalPosition('eventBg_bg')
    k = fig.getLocalScale('eventBg_bg')
    bb = fig.getMeshAABBox('eventBg_bg')
    hw = bb.getMaxEdge().getX() * k.getX()
    hh = bb.getMaxEdge().getY() * k.getY()
    cx, cy, z = p.getX() + q.getX(), p.getY() + q.getY(), p.getZ() + 0.5
    key = (round(cx, 4), round(cy, 4), round(hw, 4), round(hh, 4))
    if st.get('key') == key:
        return
    if 'left' not in st:
        sw, sb = WS_FADE_SIDE / WS_FADE_N, WS_FADE_BOTTOM / WS_FADE_N
        st['left'] = ws_strips(ui.showcase, 'l', sw, 2 * hh)
        st['right'] = ws_strips(ui.showcase, 'r', sw, 2 * hh)
        st['bottom'] = ws_strips(ui.showcase, 'b', 2 * hw, sb)
    st['key'] = key
    sw, sb = WS_FADE_SIDE / WS_FADE_N, WS_FADE_BOTTOM / WS_FADE_N
    for i in range(WS_FADE_N):
        st['left'][i].setPosition(vmath.vec3(cx - hw + (i + 0.5) * sw, cy, z))
        st['right'][i].setPosition(vmath.vec3(cx + hw - (i + 0.5) * sw, cy, z))
        st['bottom'][i].setPosition(vmath.vec3(cx, cy - hh + (i + 0.5) * sb, z))


def ws_story_chars(ui, st):
    # A character the story's camera has not reached yet (none of it in the portrait view) is hidden;
    # its alpha is the game's alpha times how far it is in view. The game's alpha is remembered: when
    # the figure no longer has the value set here, the game has changed it.
    seen = st.setdefault('chr', {})
    limit = ws_geo()['portrait']
    for key, c in ui.figurelist.items():
        if not key.startswith('chr') or not isinstance(c, dict) or c.get('figure') is None:
            continue
        fig = c['figure']
        joint = fig.getJointNameByIndex(0)
        x = fig.getLocalPosition(joint).getX()
        hw = 0.0
        try:
            k = fig.getLocalScale(joint).getX()
            hw = fig.getMeshAABBox(joint + '_chr0').getMaxEdge().getX() * abs(k) * WS_CHR_BODY
        except Exception:
            pass
        v = (limit - (abs(x) - hw)) / WS_CHR_RAMP
        v = 0.0 if v <= 0 else 1.0 if v >= 1 else v
        a = fig.getAlpha()
        rec = seen.get(key)
        if rec is None or abs(a - rec[1]) > 1e-5:
            rec = [a, a]   # [the game's alpha, the alpha set here]
            seen[key] = rec
        want = rec[0] * v if v > 0 else WS_HIDDEN
        if rec[0] <= 0:
            want = rec[0]
        if abs(want - a) > 1e-6:
            fig.setAlpha(want)
            rec[1] = fig.getAlpha()


def ws_story(mgr):
    if 'ui_episode' not in sys.modules:
        return
    ui = mgr.getUI('episode')
    if ui is None or not getattr(ui, 'figurelist', None) or 'bg' not in ui.figurelist:
        return
    st = getattr(ui, '_m72_ws', None)
    if st is None:
        st = ui._m72_ws = {}
    ws_story_bg(ui, st)
    ws_story_chars(ui, st)


def ws_wishlist(mgr):
    # The wish list drawer (quest map / base camp footer, its tab on the right edge): to the screen's
    # right edge, as on a phone (the game puts it at the column's, its closed body beside it).
    if 'ui_home_menu_wish_list' not in sys.modules:
        return
    ui = mgr.getUI('home_menu')
    wl = getattr(ui, 'wish_list_menu', None) if ui is not None else None
    m = getattr(wl, '_HomeMenuWishList__menu', None)
    if m is None or m.figure is None:
        return
    if getattr(m, '_m72_ws_moved', False):
        return
    m._m72_ws_moved = True
    import vmath
    g = ws_geo()
    p = m.figure.getLocalPosition('wishlist')
    m.figure.setLocalPosition('wishlist', vmath.vec3(p.getX() + g['half'] - g['col'], p.getY(), p.getZ()))


def ws_menu_scan(m, g, any_name=False):
    # Once per menu: widen its dark popup layers, note its full-screen backgrounds.
    import vmath
    bgs = []
    fig = m.figure
    for i in range(fig.getJointsNameNum()):
        j = fig.getJointNameByIndex(i)
        low = j.lower()
        if 'bg' not in low and 'black' not in low and not any_name:
            continue
        try:
            bb = fig.getMeshAABBox(j)
            k = fig.getLocalScale(j)
        except Exception:
            continue
        w = (bb.getMaxEdge().getX() - bb.getMinEdge().getX()) * k.getX()
        h = (bb.getMaxEdge().getY() - bb.getMinEdge().getY()) * k.getY()
        if h < 0.9 * g['h'] or w < 1.9 * g['col'] or w > 40:
            continue
        if 'black' in low:
            if w < 2 * g['half'] + 0.2:
                f = (2 * g['half'] + 0.4) / w
                fig.setLocalScale(j, vmath.vec3(k.getX() * f, k.getY(), k.getZ()))
        else:
            bgs.append((j, w / 2.0))
    m._m72_ws = bgs
    return bgs


def ws_menu_set(name, fade, g):
    # Black at one side of the screen: a solid part beyond the background, a fade over its edge.
    sets = _ws_menu.setdefault('sets', {})
    key = (name, int(round(fade * 20)))
    st = sets.get(key)
    if st is None:
        import mvge
        import vmath
        sc = _ws_mgr[0].getNowLoadingShowcase()
        fill = mvge.getSprite('m72_ws_%s%d_fill' % (name, key[1]), w=g['half'] + 1.0, h=g['h'] + 1.0, AlphaValue=1.0, BlendEnable=True)
        fill.setDiffuseColor(vmath.vec3(0.0))
        fill.setAlpha(1.0)
        sc.setFigure(fill)
        strips = []
        if key[1] > 0:
            strips = ws_strips(sc, '%s%d' % (name, key[1]), max(0.01, fade / WS_FADE_N), g['h'] + 1.0)
        st = sets[key] = {'fill': fill, 'strips': strips, 'pos': None}
    return st


def ws_menu_place(st, pos):
    import vmath
    if st['pos'] == pos:
        return
    st['pos'] = pos
    if pos is None:
        away = vmath.vec3(0.0, 100000.0, 1000.0)
        st['fill'].setPosition(away)
        for s in st['strips']:
            s.setPosition(away)
        return
    edge, side, fade, half = pos
    st['fill'].setPosition(vmath.vec3(edge - side * (half + 1.0) / 2.0, 0.0, 1000.0))
    n = max(1, len(st['strips']))
    for i, s in enumerate(st['strips']):
        s.setPosition(vmath.vec3(edge + side * (i + 0.5) * fade / n, 0.0, 1000.0))


def ws_menus(mgr):
    g = ws_geo()
    left, right = None, None
    for ui in mgr.list.values():
        ml = getattr(ui, 'menuList', None)
        if not isinstance(ml, dict):
            continue
        menus = [(m, False) for kind in ('current', 'next', 'pop') for m in ml.get(kind, {}).values()]
        title = getattr(ui, 'titleimage', None)   # the title screen's artwork (its own menu)
        if title is not None:
            menus.append((title, True))
        for m, any_name in menus:
            if getattr(m, 'figure', None) is None:
                continue
            bgs = getattr(m, '_m72_ws', None)
            if bgs is None:
                bgs = ws_menu_scan(m, g, any_name)
            for j, hw in bgs:
                x = m.figure.getJointWorldTransform(j).getTranslation().getX()
                left = x - hw if left is None else min(left, x - hw)
                right = x + hw if right is None else max(right, x + hw)
    # side 1: the left edge (black to its left, the fade inwards to the right); -1: the right edge
    for name, edge, side in (('ml', left, 1), ('mr', right, -1)):
        old = _ws_menu.get(name)
        if edge is None or abs(edge) >= g['half']:
            if old is not None:
                ws_menu_place(old, None)
            continue
        fade = max(WS_MENU_FADE_MIN, min(WS_MENU_FADE, abs(edge) - g['col']))
        st = ws_menu_set(name, fade, g)
        if old is not None and old is not st:
            ws_menu_place(old, None)
        _ws_menu[name] = st
        ws_menu_place(st, (round(edge, 4), side, fade, g['half']))


WS_BANDS = (
    # ui (or the start of its name), menu, band mesh, its top edge at |x| = WS_BAND_X above the joint
    # (measured): the footer (base camp, quest maps, menus), the quest maps' area panel above it
    ('home_menu', 'v01', 'button_buttonanm_downframe', 0.28969),
    ('quest_field_symbol_select_', 'main', 'symbol_adjust_base', -0.68336),
)
WS_BAND_X = 2.0        # the host's sample column: inside both bands, clear of their buttons and track
WS_BAND_SLOPE = 0.43   # the bands' top edges rise outwards this steeply there
_ws_band = [None]


def ws_bands(mgr):
    # The host carries the bands on past the column (curving down onto the bottom of the screen) with
    # their own colours; it needs their edges, ends and fade, sent whenever they change.
    vals = []
    if mgr is not None and widescreen():
        for uid, ver, joint, off in WS_BANDS:
            ui = mgr.getUI(uid)
            if ui is None and uid.endswith('_'):
                for k in mgr.list.keys():
                    if k.startswith(uid):
                        ui = mgr.list[k]
                        break
            m = ui.activeMenu(ver) if ui is not None else None
            of = getattr(m, 'figure', None) if m is not None else None
            if of is None or not of.getVisible(joint):
                vals += [0.0, 0.0, 0.0, 0.0]
                continue
            t = of.getJointWorldTransform(joint).getTranslation()
            top = of.getMeshAABBox(joint).getMaxEdge()
            vals += [t.getY() + off, of.getAlpha(), t.getX() + top.getX(), t.getY() + top.getY()]
    if not vals or (vals[1] <= 0 and vals[5] <= 0):
        msg = 'off'
    else:
        import uiutl
        g = ws_geo()
        land = WS_BAND_X + 0.75 * (g['half'] - WS_BAND_X)   # where the curves reach the bottom
        msg = ','.join('%.4f' % v for v in [uiutl.calcScreenScale(), WS_BAND_X, WS_BAND_SLOPE, land] + vals)
    if msg != _ws_band[0]:
        _ws_band[0] = msg
        import mvge
        mvge.openURL('m72://widescreen-bands/' + msg)


def ws_scene_fill(mgr):
    # The quest maps' 3D scenes (a map figure in a 3D showcase) end inside a landscape view: the host
    # puts a backdrop under them (a blurred copy of the previous frame), only while one is up.
    want = False
    if mgr is not None and widescreen():
        for ui in mgr.list.values():
            if getattr(ui, 'map', None) is not None and getattr(ui, 'showcase3D', None) is not None:
                want = True
                break
    if want != _ws_fill[0]:
        _ws_fill[0] = want
        import mvge
        mvge.openURL('m72://widescreen-fill/%d' % (1 if want else 0))


def ws_tick():
    # Every frame: drop the covers once the scene's UI manager exists (it adds them when it is
    # created), then keep the story scene's fades on its background.
    um = sys.modules.get('ui_manager')
    mgr = getattr(um, 'g_fieldUiManager', None) if um is not None else None
    ws_scene_fill(mgr)
    try:
        ws_bands(mgr)
    except Exception as e:
        log('widescreen: bands: %r' % (e,))
    if mgr is None or not widescreen():
        return
    if mgr is not _ws_mgr[0]:
        _ws_mgr[0] = mgr
        _ws_menu.clear()
        ws_drop_sides(mgr)
    if _ws_err[0] is mgr:
        return
    try:
        ws_story(mgr)
        ws_wishlist(mgr)
        ws_menus(mgr)
    except Exception as e:
        _ws_err[0] = mgr   # stop for this scene
        log('widescreen: %r' % (e,))


# ---- 13. Events in story order (Settings > Gameplay, off by default). The event list (base camp >
# events: the permanent events and the Eastern-arc tab) shows the events in the order they take place
# in the main story, and each one opens once the main-story chapter it comes after is cleared. Order
# and chapters come from a community timeline spreadsheet (its "permanent events by timeline" tab);
# mid-chapter events open where the game's own hint for one does (13-4: 5 of chapter 2's 8 areas,
# so 5-4 in chapter 1). Locks go through the game's own unlock list for these events
# (gk_special_event_memorial_unlock_info, lock=1 rows): a locked event is greyed out, tapping it
# names what to clear in the game's own words ("main quest 3 chapter"), and item "where to get"
# lists leave its quests disabled. Events the save has already started stay open. Events without a
# story (Megitore, the emergency raid) keep their place after these, unlocked; the April Fools
# events are in their own tab and unchanged.
EVENT_TIMELINE = (
    # (main-story area to clear first, (event field ids in reading order)); one row per sheet column
    (5, (1001, 1013)),
    # ^ mid chapter 1
    (8, (1002, 1003, 1005, 1014)),
    # ^ chapter 1
    (13, (1010,)),
    # ^ mid chapter 2
    (16, (1004, 1006, 1016, 1017, 1018)),
    # ^ chapter 2
    (24, (1008, 1009, 1015, 1019, 1012, 1021, 1022, 1023)),
    # ^ chapter 3
    (24, (1098, 1101, 1102, 1103)),
    # ^ "meeting King Solomon" 1-4: the sheet has them before chapter 6 (with some later topics); the
    #   user moved them to chapter 3
    (48, (1020, 1024, 1051)),
    # ^ chapter 5
    (52, (1025, 1026)),
    # ^ chapter 6, part 1
    (60, (1027, 1028, 1029, 1030, 1031, 1032, 1033, 1035, 1036, 1037, 1038, 1040, 1041, 1043, 1044,
          1045, 1046, 1048, 1052, 1055, 1059, 1060, 1063, 1066, 1067, 1068, 1072, 1074, 1076, 1089)),
    # ^ chapter 6
    (60, (1075, 1077, 1081, 1083, 1085, 1092, 1095, 1096, 1097)),
    # ^ chapter 6: the Eastern arc (its own tab in the game)
    (72,(1042, 1047, 1053, 1056, 1034, 1049, 1061, 1062, 1064, 1069, 1071, 1078, 1080, 1082, 1090,
          1099)),
    # ^ chapter 7
    (84, (1050,)),
    # ^ chapter 8
    (108, (1104,)),
    # ^ chapter 10
    (108, (1058, 1065, 1073, 1079)),
    # ^ after chapter 10 (anniversary / Megido Day events; the sheet says 10 or 11 per event)
    (120, (1087, 1093, 1100)),
    # ^ after chapter 11
    (130, (1105,)),
    # ^ after the main story
    (130, (1011, 1086, 1084, 1088, 1091, 1094)),
    # ^ timeline uncertain: after the main story
)
EV_MAIN_QUEST = '\xe3\x83\xa1\xe3\x82\xa4\xe3\x83\xb3\xe3\x82\xaf\xe3\x82\xa8\xe3\x82\xb9\xe3\x83\x88'   # "main quest"
EV_CHAPTER = '\xe7\xab\xa0'   # "chapter"
_ev_tables = [None]


def event_story_order():
    return option('event_order', False)


def ev_tables():
    # ({event field id: place in the list}, {event field id: (flag it needs, text naming it)})
    if _ev_tables[0] is None:
        from database import runSql
        last = {}   # area -> (its last normal quest, the flag that quest sets when first cleared)
        rows = runSql('SELECT l.type AS area, l.quest_id AS quest, i.on_cleared_gameflag_id AS flag '
                      'FROM gk_quest_list l JOIN gk_quest_info i ON i.id = l.quest_id '
                      'WHERE l.category = 1 AND l.difficulty = 1') or {}
        for r in rows.itervalues():
            area, quest, flag = int(r['area']), int(r['quest']), int(r['flag'] or 0)
            if flag > 0 and (area not in last or quest > last[area][0]):
                last[area] = (quest, flag)
        ends = {}   # a chapter's last area -> the chapter
        for r in (runSql('SELECT chapter_id, MAX(id) AS area FROM gk_quest_field GROUP BY chapter_id') or {}).itervalues():
            ends[int(r['area'])] = int(r['chapter_id'])
        place, gate = {}, {}
        for area, ids in EVENT_TIMELINE:
            quest, flag = last[area]
            if area in ends:
                text = '%s %d%s' % (EV_MAIN_QUEST, ends[area], EV_CHAPTER)   # the game's style for a chapter
            else:
                text = '%s %d-%d' % (EV_MAIN_QUEST, area, quest % 10)       # ... and for one quest
            for fid in ids:
                place[fid] = len(place) + 1
                gate[fid] = (flag, text)
        _ev_tables[0] = (place, gate)
    return _ev_tables[0]


def ev_started(field_id):
    from user_data import g_UserData
    info = g_UserData.getSpecialEvent(field_id)
    return bool(info) and info.get('progress', 0) > 0


def patch_event_order(mod):
    orig_list = getattr(mod, 'GK_SPECIAL_EVENT_MEMORIAL_INFO_LIST', None)
    orig_unlock = getattr(mod, 'GK_SPECIAL_EVENT_MEMORIAL_UNLOCK_INFO', None)
    if orig_list is None or orig_unlock is None:
        return False                      # still importing
    if getattr(orig_list, '_m72', False):
        return True

    def GK_SPECIAL_EVENT_MEMORIAL_INFO_LIST(*args, **kwargs):
        # {id: event}; the event list sorts by id, so the ids are renumbered in the timeline's order
        # (nothing else reads them: the other callers look events up by field id or title).
        rv = orig_list(*args, **kwargs)
        if not event_story_order():
            return rv
        try:
            place = ev_tables()[0]
            out = {}
            for v in rv.itervalues():
                v = dict(v, id=place.get(int(v['field_id']), 10000 + int(v['id'])))
                out[v['id']] = v
            return out
        except Exception as e:
            log('event order: %r' % (e,))
            return rv

    def GK_SPECIAL_EVENT_MEMORIAL_UNLOCK_INFO(field_id, *args, **kwargs):
        # [{id, field_id, flag, lock, text}]: a lock=1 row keeps the event closed until its flag is set;
        # id 0 lists the main-story chapter before the game's own requirements (other events).
        rv = orig_unlock(field_id, *args, **kwargs)
        if not event_story_order():
            return rv
        try:
            g = ev_tables()[1].get(int(field_id))
            if g is None or ev_started(field_id):
                return rv
            return [{'id': 0, 'field_id': field_id, 'flag': g[0], 'lock': 1, 'text': g[1]}] + list(rv)
        except Exception as e:
            log('event lock: %r' % (e,))
            return rv

    GK_SPECIAL_EVENT_MEMORIAL_INFO_LIST._m72 = True
    mod.GK_SPECIAL_EVENT_MEMORIAL_INFO_LIST = GK_SPECIAL_EVENT_MEMORIAL_INFO_LIST
    mod.GK_SPECIAL_EVENT_MEMORIAL_UNLOCK_INFO = GK_SPECIAL_EVENT_MEMORIAL_UNLOCK_INFO
    return True


# ---- 14. Event prologues stay readable. Each event part's opening scene (gk_special_event_quest_map
# first_field_episode_id, "prologue") plays once, right after the "start this event?" prompt. The
# event's story list (event map > read the story) files it first under the part's first chapter, but
# lets it be read only once that part's first quest is cleared, and keeps the whole chapter entry
# locked until then; so after watching it there was no way back to it for a while. It now opens as
# soon as it has been played (the event's progress for that part is past the prompt: 2 for part 1,
# 12 for part 2), together with its chapter entry; the chapter's other scenes keep their own rules.
_ev_prologues = {}


def event_prologues(event_id):
    # {opening scene's episode id: part} for one event
    if event_id not in _ev_prologues:
        from database import runSql
        rows = runSql('SELECT part, first_field_episode_id AS ep FROM gk_special_event_quest_map '
                      'WHERE event_id = %d' % event_id) or {}
        _ev_prologues[event_id] = dict((int(r['ep']), int(r['part'])) for r in rows.itervalues()
                                       if int(r['ep'] or 0) > 0)
    return _ev_prologues[event_id]


def open_played_prologues(event_id, chapters):
    # chapters: the story list's {index: {'title', 'name', 'unlock', 'episodes': [{'data', 'enable'}]}}
    prologues = event_prologues(event_id)
    if not prologues:
        return
    from user_data import g_UserData
    info = g_UserData.getSpecialEvent(event_id) or {}
    progress = int(info.get('progress', 0) or 0)
    for chapter in chapters.itervalues():
        for ep in chapter.get('episodes') or ():
            part = prologues.get(int(ep['data']['story_index']))
            if part is not None and not ep['enable'] and progress >= 2 + (part - 1) * 10:
                ep['enable'] = True
                chapter['unlock'] = True
                log('event %d: opening scene of part %d readable' % (event_id, part))


def patch_event_story(mod):
    cls = getattr(mod, 'SpecialEvent002QuestField', None)
    if cls is None:
        return False                      # still importing
    if getattr(cls, '_m72_patched', False):
        return True
    orig = cls.getEpisodeList

    def getEpisodeList(self, *args, **kwargs):
        fresh = getattr(self, 'episodeInfoList', None) is None   # built once, then cached
        rv = orig(self, *args, **kwargs)
        if fresh and rv:
            try:
                open_played_prologues(int(self.manager.getQuestCategory()), rv)
            except Exception as e:
                log('event prologue: %r' % (e,))
        return rv

    cls.getEpisodeList = getEpisodeList
    cls._m72_patched = True
    return True


# ---- 15. Free Sopia shop (Settings > Cheats, off by default). The Sopia shop (market_shelf_ougi, from
# the summon screen: 51 items, all unlimited, all paid in Sopia = item 13) takes nothing. Its prices
# stay as they are: the shop treats an unlimited item priced 0 as sold out, so instead the shop screen
# reads the Sopia balance as at least SOPIA_SHOWN (every item buyable, in any amount the quantity
# picker allows) and the payment itself is skipped - UserData.addItem_uniqueID with
# change_by='spend_sopia', which only this shop uses (single and multi-item purchases alike). The
# player's real Sopia is never changed.
SOPIA_ITEM = 13          # gk_item id (common item 13, ITEM_ID_OUGI_TOKEN)
SOPIA_SHOWN = 99999


def free_sopia():
    return option('free_sopia_shop', False)


def patch_shop(mod):
    cls = getattr(mod, 'FieldUI_Shop', None)
    if cls is None:
        return False                      # still importing
    if getattr(cls, '_m72_patched', False):
        return True
    orig_num = cls.getPossessionItemNum

    def getPossessionItemNum(self, item_type, item_id, *args, **kwargs):
        n = orig_num(self, item_type, item_id, *args, **kwargs)
        if item_type == 0 and item_id == SOPIA_ITEM and free_sopia():
            return max(n, SOPIA_SHOWN)
        return n

    cls.getPossessionItemNum = getPossessionItemNum
    import user_data
    ud = user_data.UserData
    if not getattr(ud.addItem_uniqueID, '_m72_sopia', False):
        orig_add = ud.addItem_uniqueID

        def addItem_uniqueID(self, unique_item_id, item_num=1, change_by=None, *args, **kwargs):
            if change_by == 'spend_sopia' and unique_item_id == SOPIA_ITEM and item_num < 0 and free_sopia():
                log('free sopia shop: %d sopia not taken' % -item_num)
                return None
            return orig_add(self, unique_item_id, item_num, change_by, *args, **kwargs)

        addItem_uniqueID._m72_sopia = True
        ud.addItem_uniqueID = addItem_uniqueID
    cls._m72_patched = True
    return True


TARGETS = {'ui_manager': patch_ui_manager, 'user_data': patch_user_data, 'mvge': patch_mvge,
           'ui_field_gacha': patch_gacha_ui, 'network': patch_network, 'battle_unit_manager': patch_battle_units,
           'common_def': patch_common_def, 'database': patch_database, 'battle_main': patch_battle_main,
           '__main__': patch_battle_main, 'ui_powerup_list': patch_powerup_list,
           'ui_quest_special_event002': patch_event_story, 'ui_field_shop': patch_shop}
_done = {}


def scan():
    for name, fn in TARGETS.items():
        mod = sys.modules.get(name)
        if mod is None or _done.get(name) is mod:
            continue
        try:
            if fn(mod):
                _done[name] = mod
        except Exception as e:
            log('patching %s failed: %r' % (name, e))


_orig_import = __builtin__.__import__


def _import_hook(name, *args, **kwargs):
    mod = _orig_import(name, *args, **kwargs)
    if name in TARGETS:
        scan()
    return mod


if not getattr(__builtin__.__import__, '_m72_hook', False):
    _import_hook._m72_hook = True
    __builtin__.__import__ = _import_hook
scan()
