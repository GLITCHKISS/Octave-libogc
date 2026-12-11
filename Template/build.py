"""OctTemplate's own build step: DolphinWorks runs this on every Build, after it has converted Raw/ into assets and
before Octave packages the game -- for what the game makes for itself (data as C++ tables, pictures cut or
recoloured, levels from a file...).

    PROJECT   this project's folder (also the working folder)
    OCTAVE    Octave-libogc's folder: octkit (Tools/octkit.py) imports from it

A failure (an exception, or a non-zero exit) stops the build, with its output in the log. By hand:
    set PROJECT=<this folder> & set PYTHONPATH=<Octave>\\Tools & python build.py
"""
import os
from pathlib import Path

import octkit           # Octave's asset writers: write_texture, write_sound, write_music, write_material, write_mesh

PROJECT = Path(os.environ.get('PROJECT', Path(__file__).resolve().parent))


def cpp(value):
    """A Python number, bool or list of them as a C++ initializer."""
    if isinstance(value, (list, tuple)):
        return '{ ' + ', '.join(cpp(v) for v in value) + ' }'
    if isinstance(value, bool):
        return 'true' if value else 'false'
    if isinstance(value, float):
        return repr(value) + 'f'
    return repr(value)


# An example: game data written as a C++ header the game includes (#include "Levels.h").
levels = {'count': 3, 'speeds': [1.0, 1.5, 2.0]}
header = '// Made by build.py: change it there.\n#pragma once\n\n'
header += f'static const int kLevelCount = {cpp(levels["count"])};\n'
header += f'static const float kLevelSpeeds[] = {cpp(levels["speeds"])};\n'
(PROJECT / 'Source' / 'Levels.h').write_text(header)
print('build.py: wrote Source/Levels.h')
