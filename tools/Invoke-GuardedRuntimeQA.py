"""Future Cinema runtime QA entrypoint. Wrap entire owned QA lifecycle.
Functional QA: --usage functional. Controlled performance QA: --usage benchmark (legacy default).
No direct launch, no manual ACK, no change to existing build or active session."""
import subprocess,sys
from pathlib import Path
runner=Path(__file__).resolve().parents[1]/'_Audit/SharedResourceArbitration_20261202/guarded_runner.py'
if __name__=='__main__':
 if not sys.argv[1:] or '--inspect' in sys.argv[1:]:
  raise SystemExit(subprocess.call([sys.executable,str(runner),'--inspect']))
 if '--' not in sys.argv[1:]:raise SystemExit('Usage: python Invoke-GuardedRuntimeQA.py [--usage functional|benchmark] [--cwd PATH] -- COMMAND ARG ...')
 raise SystemExit(subprocess.call([sys.executable,str(runner),'--role','cinema',*sys.argv[1:]]))
