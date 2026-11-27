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

    cls.initialize = initialize
    cls.hasOfflineStartData = hasOfflineStartData
    cls.save = save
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


TARGETS = {'ui_manager': patch_ui_manager, 'user_data': patch_user_data}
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
