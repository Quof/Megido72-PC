# Debug helper for m72host --py: visits the game's destinations one after another and screenshots
# each, to find what breaks. Use with a throwaway profile, e.g.
#   m72host --profile sweep --fresh-save --py patches/debug/sweep.py --taps 900:360:900 --seconds 600
# The engine starts a new Python interpreter for every scene, so the position in the list is kept in
# a small file in the save area. Output: "[sweep] ..." log lines and shots/sweep_NN_name.png.
# Python 2.7, ASCII only.
import sys
import __builtin__

DESTS = [   # destinations the game itself reaches by scene change (menus inside them need taps)
    ('basecamp_p0', 'scene_basecamp.scrp?point=0'),
    ('basecamp_p1', 'scene_basecamp.scrp?point=1'),
    ('basecamp_p2', 'scene_basecamp.scrp?point=2'),
    ('basecamp_p3', 'scene_basecamp.scrp?point=3'),
    ('basecamp_p4', 'scene_basecamp.scrp?point=4'),
    ('basecamp_p5', 'scene_basecamp.scrp?point=5'),
    ('quest_cat1', 'quest_main.scrp?category=1'),
    ('quest_cat2', 'quest_main.scrp?category=2'),
    ('quest_cat3', 'quest_main.scrp?category=3'),
    ('quest_cat4', 'quest_main.scrp?category=4'),
    ('quest_cat5', 'quest_main.scrp?category=5'),
    ('quest_cat6', 'quest_main.scrp?category=6'),
    ('menu_system', 'scene_menu.scrp?ui_name=field_system'),
    ('menu_chara_intro', 'scene_menu.scrp?ui_name=character_introduction'),
    ('menu_colosseum', 'scene_menu.scrp?ui_name=colosseum_top'),
    ('menu_tour', 'scene_menu.scrp?ui_name=tour_top'),
    ('menu_kinniki', 'scene_menu.scrp?ui_name=kinniki_top'),
    ('menu_kinniki_hard', 'scene_menu.scrp?ui_name=kinniki_hard_top'),
    ('raidcamp', 'scene_raidcamp.scrp'),
    ('tower', 'scene_ordeal_tower.scrp?field_id=4'),
    ('story_reader', 'scene_first_start_recollection.scrp?state=0'),
    ('episode', 'scene_episode.scrp?episode_id=1000001&backscene=scene_basecamp'),
    ('minigame_ignis', 'scene_minigame_ignis.scrp'),
    ('staffroll', 'scene_staffroll.scrp?nextscene=scene_basecamp&point=0'),
    ('end', 'scene_basecamp.scrp?point=0'),
]
SYS = 'scene_menu.scrp?ui_name=field_system'
UI_DESTS = [   # (name, scene, taps in 720x1280 design coordinates; a screenshot follows each tap)
    ('sys_official', SYS, [(180, 228)]),
    ('sys_inquiry', SYS, [(540, 228)]),
    ('sys_terms', SYS, [(180, 402), (360, 400)]),
    ('sys_help', SYS, [(540, 402), (360, 400)]),
    ('sys_transfer', SYS, [(180, 571)]),
    ('sys_options', SYS, [(540, 571)]),
    ('sys_share', SYS, [(180, 740)]),
    ('sys_profile', SYS, [(540, 740)]),
    ('sys_costume', SYS, [(540, 908)]),
    ('sys_download', SYS, [(180, 1072), (360, 760)]),
    ('end', 'scene_basecamp.scrp?point=0', []),
]
# plan: patches/debug/sweep_plan_ui.py (run first) selects the menu flows
if getattr(__builtin__, '_m72_sweep_plan', None) == 'ui':
    DESTS = UI_DESTS
if getattr(__builtin__, '_m72_sweep_dests', None):   # a custom list set by an earlier --py script
    DESTS = __builtin__._m72_sweep_dests
DESTS = [d if len(d) == 3 else (d[0], d[1], []) for d in DESTS]
STATE = '/data/user/0/com.dena.a12021245/files/m72_sweep.txt'
SHOT_AT, NEXT_AT = 7.0, 9.0   # seconds in each scene


def log(msg):
    try:
        sys.__stderr__.write('[sweep] ' + msg + '\n')
        sys.__stderr__.flush()
    except Exception:
        pass


def get_index():
    try:
        return int(open(STATE).read().strip() or '0')
    except Exception:
        return 0


def set_index(i):
    try:
        f = open(STATE, 'w')
        f.write(str(i))
        f.close()
    except Exception as e:
        log('state write failed %r' % (e,))


st = {'t': 0.0, 'shot': False, 'next': False, 'scene': None}


def _install():
    mvge = sys.modules.get('mvge')
    if mvge is None or getattr(mvge.sync, '_sweep', False):
        return mvge is not None
    orig_sync = mvge.sync

    def sync(*a, **k):
        try:
            f = sys._getframe(1)
            base = f.f_code.co_filename.replace('\\', '/').rsplit('/', 1)[-1].split('.')[0]
            while f is not None and f.f_back is not None:   # outermost game frame = the scene
                f = f.f_back
            scene = f.f_code.co_filename.replace('\\', '/').rsplit('/', 1)[-1].split('.')[0] if f else base
            if st['scene'] != scene:
                st['scene'] = scene
                log('in scene %s (index %d)' % (scene, get_index()))
            if scene == 'scene_title':   # back at the title (start, or after a game error): tap through
                st['t'] += mvge.getElapsedTime()
                if st['t'] > 5.0:   # retry until the title accepts it
                    st['t'] = 0.0
                    st['n'] = st.get('n', 0) + 1
                    if get_index() > 0 and st['n'] <= 4:
                        mvge.openURL('m72://shot/title_after_%02d_%d' % (get_index() - 1, st['n']))
                    mvge.openURL('m72://tap/360/900')
            elif scene not in ('title', 'scene_first_start', 'battle_main'):
                st['t'] += mvge.getElapsedTime()
                i = get_index()   # next destination; this scene is DESTS[i - 1]
                cur = DESTS[i - 1] if i > 0 else ('start', '', [])
                label = 'sweep_%02d_%s' % (i - 1, cur[0]) if i > 0 else 'sweep_start'
                if st['t'] > SHOT_AT and not st['shot']:
                    st['shot'] = True
                    mvge.openURL('m72://shot/' + label)
                # taps: tap at SHOT_AT + 1 + 4k, screenshot 3 s later
                tk = st.get('k', 0)
                if tk < len(cur[2]):
                    if st['t'] > SHOT_AT + 1 + 4 * tk and not st.get('tapped_%d' % tk):
                        st['tapped_%d' % tk] = True
                        mvge.openURL('m72://tap/%d/%d' % cur[2][tk])
                    if st['t'] > SHOT_AT + 4 + 4 * tk:
                        mvge.openURL('m72://shot/%s_tap%d' % (label, tk + 1))
                        st['k'] = tk + 1
                if st['t'] > NEXT_AT + 4 * len(cur[2]) and not st['next']:
                    st['next'] = True
                    if i < len(DESTS):
                        name, url = DESTS[i][0], DESTS[i][1]
                        set_index(i + 1)
                        log('-> %d %s: %s' % (i, name, url))
                        mvge.requestNextScene('app-script://SERVER/DBGK011/' + url)
                    else:
                        log('sweep finished')
        except Exception as e:
            log('sweep error %r' % (e,))
        return orig_sync(*a, **k)

    sync._sweep = True
    mvge.sync = sync
    return True


_orig_import = __builtin__.__import__
_ready = [False]


def _import(name, *args, **kwargs):
    mod = _orig_import(name, *args, **kwargs)
    if not _ready[0]:
        _ready[0] = _install()
    return mod

__builtin__.__import__ = _import
_ready[0] = _install()
