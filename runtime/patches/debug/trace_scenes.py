# Debug helper for m72host --py: logs where the game's scene scripts are waiting.
#   - every time the caller of mvge.sync() (the per-frame wait) moves to another line, logs the
#     scene file/function/line and the scene's title_state / state variables;
#   - wraps the functions of the 'network' module and logs falsy results (the title loops on them).
# Output goes to the runtime log as "[guest stderr] [trace] ...". Python 2.7, ASCII only.
import sys

def log(msg):
    try:
        sys.__stderr__.write('[trace] ' + msg + '\n')
        sys.__stderr__.flush()
    except Exception:
        pass

log('sys.stderr is %r' % (sys.stderr,))

_last = [None]
_wrapped = set()
_fails = {}


def _wrap_module(name):
    mod = sys.modules.get(name)
    if mod is None or name in _wrapped:
        return
    _wrapped.add(name)
    count = 0
    for attr, fn in list(mod.__dict__.items()):
        if type(fn).__name__ != 'function' or getattr(fn, '__module__', None) != name:
            continue

        def make(attr, fn):
            def wrapper(*a, **k):
                rv = fn(*a, **k)
                if not rv and rv is not None:
                    n = _fails.get(attr, 0) + 1
                    _fails[attr] = n
                    if n <= 3 or n in (10, 100, 1000):
                        log('%s.%s -> %r (x%d)' % (name, attr, rv, n))
                return rv
            wrapper.__name__ = fn.__name__
            return wrapper
        setattr(mod, attr, make(attr, fn))
        count += 1
    log('wrapped %d functions of %s' % (count, name))


def _install():
    mvge = sys.modules.get('mvge')
    if mvge is None or getattr(mvge.sync, '_traced', False):
        return mvge is not None
    orig_sync = mvge.sync

    def sync(*a, **k):
        try:
            f = sys._getframe(1)
            base = f.f_code.co_filename.replace('\\', '/').rsplit('/', 1)[-1]
            g = f.f_globals
            extra = []
            for v in ('title_state',):
                if v in g:
                    extra.append('%s=%r' % (v, g[v]))
            st = f.f_locals.get('state')
            if st is not None:
                extra.append('state=%r' % (st,))
            key = (base, f.f_code.co_name, f.f_lineno, tuple(extra))
            if key != _last[0]:
                _last[0] = key
                log('sync from %s:%s:%d %s' % (base, f.f_code.co_name, f.f_lineno, ' '.join(extra)))
            for m in ('network',):
                if m not in _wrapped:
                    _wrap_module(m)
        except Exception as e:
            log('trace error %r' % (e,))
        return orig_sync(*a, **k)

    sync._traced = True
    mvge.sync = sync
    log('tracing mvge.sync')
    return True


# Runs at interpreter start, possibly before the engine registers mvge: retry on imports.
import __builtin__
_orig_import = __builtin__.__import__
_ready = [False]


def _import(name, *args, **kwargs):
    mod = _orig_import(name, *args, **kwargs)
    if not _ready[0]:
        _ready[0] = _install()
    return mod

__builtin__.__import__ = _import
_ready[0] = _install()
