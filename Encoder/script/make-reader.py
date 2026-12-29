"""Share the composition reader between the menu command and the app."""
import sys
from pathlib import Path
def generate(adobe):
    template=(adobe/'Reader.jsx.in').read_text()
    command=(adobe/'Blood Export.jsx').read_text()
    read=command[command.index('    function need('):command.index('    function settings()')]
    if not ('function read(c)' in read and 'BLOOD_FRESH_VIDEO' in read and
            template.count('@@read@@')==template.count('@@input@@')==template.count('@@reply@@')==1):
        raise ValueError("Expected the After Effects composition reader")
    if any(x in read for x in ('system.', 'callSystem', 'saveDialog', 'prompt(', 'eval(', '$.evalFile', 'app.quit')):
        raise ValueError("Unexpected action in the composition reader")
    return template.replace('@@read@@',read)
if __name__=='__main__':
    Path(sys.argv[2]).write_text(generate(Path(sys.argv[1])))
