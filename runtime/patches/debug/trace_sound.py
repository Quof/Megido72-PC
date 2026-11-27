# Debug helper for m72host --py: logs the game's music/SE requests (SoundManager) and the volumes it
# computes. Output: "[guest stderr] [sound] ...". Python 2.7, ASCII only.
import sys
import __builtin__


def log(msg):
    try:
        sys.__stderr__.write('[sound] ' + msg + '\n')
        sys.__stderr__.flush()
    except Exception:
        pass


def patch(mod):
    if getattr(mod, '_traced', False) or not hasattr(mod, 'playMusic'):
        return
    mod._traced = True
    for name in ('playMusic', 'playMusic_fromId', 'stopMusic', 'playVoice', 'playSE'):
        fn = getattr(mod, name, None)
        if fn is None:
            continue

        def make(name, fn):
            def wrapper(*a, **k):
                try:
                    root = mod.SoundMasterVolume.getVolumeRoot()
                    master = mod.SoundMasterVolume.getMasterVolume()
                except Exception as e:
                    root, master = '?', repr(e)
                rv = fn(*a, **k)
                log('%s%r -> %r (root=%r master=%r)' % (name, a, rv, root, master))
                if name.startswith('playMusic'):
                    try:
                        import mvge
                        for kw in ('DB_EMBED_BGM', 'DB_EMBED_SE', 'DB_UI', 'DBGK_BGM002', 'MEDIASERVER'):
                            log('  URI keyword %s = %r' % (kw, mvge.getURIKeyword(kw)))
                    except Exception as e:
                        log('  keyword error %r' % (e,))
                    try:
                        import database
                        col = 'name' if name == 'playMusic' else 'id'
                        info = database.runSql("SELECT * FROM gk_bgm WHERE %s = '%s';" % (col, a[0]))
                        for v in info.values():
                            log('  bgm row: %r' % (v,))
                    except Exception as e:
                        log('  db error %r' % (e,))
                return rv
            return wrapper
        setattr(mod, name, make(name, fn))
    log('tracing SoundManager')
    try:
        import mvge
        for k in ('DB_EMBED_BGM', 'DB_EMBED_SE', 'DB_EMBED', 'DB_UI', 'MEDIASERVER', 'DBGK_BGM002'):
            log('  URI keyword %s = %r' % (k, mvge.getURIKeyword(k)))
    except Exception as e:
        log('  keyword error %r' % (e,))


_orig = __builtin__.__import__


def _imp(name, *a, **k):
    m = _orig(name, *a, **k)
    sm = sys.modules.get('SoundManager')
    if sm is not None:
        try:
            patch(sm)
        except Exception as e:
            log('error %r' % (e,))
    return m

__builtin__.__import__ = _imp
