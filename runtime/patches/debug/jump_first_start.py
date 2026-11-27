# Debug helper for m72host --py: when a NEW game's opening scene (scene_first_start) starts for the
# first time, jump straight to step JUMP_TO instead of the introduction. Use with --new-game.
# Steps: 1 intro, 2 demo battle, 3 prologue, 4..12 battles/episodes/summon, 13 player name,
#        14 4th episode, 15 opening movie, 17 end. Python 2.7, ASCII only.
import sys
import __builtin__

JUMP_TO = 13


def log(msg):
    try:
        sys.__stderr__.write('[jump] ' + msg + '\n')
        sys.__stderr__.flush()
    except Exception:
        pass


_orig_import = __builtin__.__import__


def _import(name, *args, **kwargs):
    mod = _orig_import(name, *args, **kwargs)
    if name == 'mvge':
        try:
            f = sys._getframe(1)
            base = f.f_code.co_filename.replace('\\', '/').rsplit('/', 1)[-1]
            # only when it runs as the scene itself (the title also imports it as a module)
            if base.split('.')[0] == 'scene_first_start' and f.f_globals.get('__name__') == '__main__':
                data = mod.getPersistentData('temp_data', prefix='tmp_')
                if data.get('first_start_info', {}).get('state', 0) == 0 and not data.get('_m72_jumped'):
                    data['first_start_info'] = {'state': JUMP_TO}
                    data['_m72_jumped'] = 1
                    mod.savePersistentData('temp_data', data, prefix='tmp_')
                    log('opening scene: jumping to step %d' % JUMP_TO)
        except Exception as e:
            log('error %r' % (e,))
    return mod

__builtin__.__import__ = _import
