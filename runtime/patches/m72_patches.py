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
#    per completed main chapter or event (counted from the save, minus pulls used): 3 summonable Megido
#    the player does not own + 7 summonable orbs they do not own, random once they own them all.
# 7. No Overleveling Bosses (Hard Mode, off by default): units above a quest's recommended level fight
#    at it, evolution capped to match (only the battle's copy of each unit).
# 10. Quicker screen changes: slow queries on the game's master database are answered from a cache
#     folder after the first time.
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

    cls.initialize = initialize
    cls.hasOfflineStartData = hasOfflineStartData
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
        result = orig_sync(*args, **kwargs)
        _frame[0] += 1
        if _frame[0] % 15 == 0:
            try:
                poll_commands()
            except Exception as e:
                log('poll error: %r' % (e,))
        return result

    sync_hook._m72 = True
    mod.sync = sync_hook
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
# become one with a free 10-pull per completed chapter or event: 3 summonable Megido the player does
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


# Main story: the flag the game sets when a chapter's last story quest is first cleared (the same flags
# its own progress display uses; quest library states are not written in beginner mode).
CHAPTER_DONE_FLAGS = (1000804, 1001604, 1002404, 1003604, 1004804, 1006004, 1007204, 1008404, 1009604,
                      1010804, 1012004, 1013001)
_event_ends = [None]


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


def completed_chapters_and_events():
    from user_data import g_UserData
    from common_def import QUEST_STATE_CLEAR
    n = sum(1 for f in CHAPTER_DONE_FLAGS if g_UserData.getGameFlag(f))
    for eid, quests in event_end_quests().items():
        if all(g_UserData.getSpecialEventQuestState(eid, q) >= QUEST_STATE_CLEAR for q in quests):
            n += 1
    return n


def pulls_earned():
    return completed_chapters_and_events()


def pulls_left():
    return max(0, pulls_earned() - pulls_used())


def nrg_banner(after_pull):
    earned, used = pulls_earned(), pulls_used()
    left = max(0, earned - used)
    log('no random gacha: %d free 10-pulls earned (completed chapters + events), %d used' % (earned, used))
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


TARGETS = {'ui_manager': patch_ui_manager, 'user_data': patch_user_data, 'mvge': patch_mvge,
           'ui_field_gacha': patch_gacha_ui, 'network': patch_network, 'battle_unit_manager': patch_battle_units}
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
