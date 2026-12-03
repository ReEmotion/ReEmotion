"""Original EE/IOP BIOS cycle observations; imported by the manual validator."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess

MAGIC = 0x4b435931
SAMPLES, ROWS, PACKET_BYTES = 32, 32, 8736
PCSX2_BINARY = '198c08537a90d8c65a1d9da73fd678db489a795781d24951019732f729d94af9'
NAMES = {0: 'empty', 1: 'nop16', 2: 'nop64', 3: 'multu_mflo_x4',
         4: 'divu_mflo_x4', 6: 'GetTimerCounter', 7: 'empty_interrupts_enabled',
         8: 'GetThreadId', 9: 'GetMemorySize',
         10: 'EndOfHeap', 11: 'GetOsdConfigParam', 12: 'ReferThreadStatus',
         16: 'WaitSema_available', 17: 'PollSema_available', 18: 'PollSema_empty',
         19: 'SignalSema_space', 20: 'SignalSema_full',
         21: 'CreateSema', 22: 'DeleteSema',
         24: 'CpuSuspendIntr_enabled', 25: 'CpuSuspendIntr_disabled',
         26: 'CpuResumeIntr_enable', 27: 'CpuResumeIntr_disabled'}


def parse_packet(data, cpu):
    if len(data) != PACKET_BYTES:
        raise ValueError('Truncated kernel-cycle packet')
    magic, version, actual_cpu, count, samples, counter, mode, checks = struct.unpack_from('<8I', data)
    expected_ids = ({0, 1, 2, 7, 8, 9, 10, 11, 12, 16, 17, 18, 19, 20, 21, 22} if cpu == 1 else
                    {0, 1, 2, 3, 4, 6, 7, 8, 16, 17, 18, 19, 20, 21, 22, 24, 25, 26, 27} |
                    set(range(32, 38)) | set(range(48, 54)))
    if (magic, version, actual_cpu, samples) != (MAGIC, 1, cpu, SAMPLES) or count > ROWS:
        raise ValueError('Invalid kernel-cycle packet header')
    result = dict(cpu='EE' if cpu == 1 else 'IOP', checks=checks, counter=counter,
                  mode=mode, rows=[], raw_sha256=hashlib.sha256(data).hexdigest())
    for i in range(count):
        words = struct.unpack_from('<68I', data, 32 + i * 272)
        case, size, flags, target = words[:4]
        ticks, returns = list(words[4:36]), list(words[36:68])
        name = NAMES.get(case, 'memcpy' if 32 <= case < 38 else
                         'memset' if 48 <= case < 54 else 'unknown')
        ordered = sorted(ticks)
        result['rows'].append(dict(id=case, name=name, size=size, flags=flags,
            target=target, ticks=ticks, returns=returns, minimum=ordered[0],
            maximum=ordered[-1], median_low=ordered[15], median_high=ordered[16]))
    ids = [r['id'] for r in result['rows']]
    if len(ids) != len(set(ids)) or set(ids) != expected_ids:
        raise ValueError('Missing, duplicate or unexpected kernel-cycle cases')
    by_id = {r['id']: r for r in result['rows']}
    empty = by_id[0]['minimum']
    for r in result['rows']:
        r['matching_empty_id'] = 0 if r['flags'] & 1 else 7
        r['extra_over_matching_empty_minimum'] = r['minimum'] - by_id[r['matching_empty_id']]['minimum']
        r['extra_over_empty_minimum'] = r['minimum'] - empty
        if cpu == 2:
            # In the pinned recompiler model the local empty JR/NOP is2 cycles.
            # This includes the import thunk and original service, not only its body.
            r['pcsx2_iop_call_path_cycles'] = r['minimum'] - empty + 2
    expected = {1: 16, 2: 64, 3: 36, 4: 168} if cpu == 2 else {}
    calibration = []
    for case, delta in expected.items():
        actual = [a-b for a, b in zip(by_id[case]['ticks'], by_id[0]['ticks'])]
        calibration.append(dict(id=case, expected=delta, actual=actual,
                                passed=all(x == delta for x in actual)))
    if cpu == 1:
        d16 = by_id[1]['extra_over_empty_minimum']
        d64 = by_id[2]['extra_over_empty_minimum']
        # recMFC0 calls scaleblockcycles_clear(): the pinned reference rounds
        # estimated block costs to whole cycles (minimum1). ELF layout and block
        # boundaries can therefore change these deltas. Retain nonlinearity as
        # evidence; NOP count is not an independent EE cycle oracle.
        progression = [b > a > z for z, a, b in zip(
            by_id[0]['ticks'], by_id[1]['ticks'], by_id[2]['ticks'])]
        calibration.append(dict(name='Count progression, not instruction-cycle calibration',
            nop16_extra=d16, nop64_extra=d64, linear=d64 == 4*d16,
            passed=all(progression)))
    result['calibration'] = calibration
    result['passed'] = checks == 0 and all(x['passed'] for x in calibration)
    return result


GDB_SOURCE = '''import gdb,json
from pathlib import Path
c=json.loads(config_path.read_text());o=config_path.parent
gdb.execute('set pagination off');gdb.execute('set confirm off')
gdb.execute('set debuginfod enabled off');gdb.execute('handle SIGSEGV nostop noprint pass')
gdb.execute('break VMManager::Internal::EntryPointCompilingOnCPUThread()');gdb.execute('run')
f=gdb.selected_inferior();bias=None
for line in Path('/proc/'+str(f.pid)+'/maps').read_text().splitlines():
 p=line.split(maxsplit=5)
 if len(p)==6 and p[5]==c['exe'] and int(p[2],16)==0:bias=int(p[0].split('-')[0],16)
assert bias is not None
u64=lambda p:int.from_bytes(f.read_memory(p,8).tobytes(),'little')
h=c['host_symbols']
ram=u64(bias+h['eeMem'])
ioram=u64(bias+h['iopMem'])
fast=u64(bias+h['vtlb_private::vtlbdata']+h['fastmem_offset'])
assert ram and fast
u32=lambda p:int.from_bytes(f.read_memory(p,4).tobytes(),'little')
state=dict(pid=f.pid,ram=ram,fastmem=fast,complete=False,
           ee_recompiler=u64(bias+h['Cpu'])==bias+h['recCpu'],
           iop_recompiler=u64(bias+h['psxCpu'])==bias+h['psxRec'])
(o/'inferior.json').write_text(json.dumps(state,indent=2))
gdb.execute('delete breakpoints')
class Done(gdb.Breakpoint):
 def __init__(self,a):
  super().__init__('*(unsigned int*)'+hex(a),type=gdb.BP_WATCHPOINT,wp_class=gdb.WP_WRITE,internal=True)
 def stop(self):
  value=u32(ram+c['symbols']['kernel_cycles_done'])
  if value not in (1,2):return False
  state.update(complete=True,result=value)
  for n in ('ee','iop'):
   (o/(n+'.bin')).write_bytes(f.read_memory(ram+c['symbols']['kernel_cycles_'+n],8736).tobytes())
  packet=ram+c['symbols']['kernel_cycles_iop'];entries=[]
  for i in range(min(u32(packet+12),32)):
   row=packet+32+i*272;target=u32(row+12);physical=target&0x1fffffff
   if physical+8>0x200000:continue
   word=u32(ioram+physical)
   resolved=((target+4)&0xf0000000)|((word&0x3ffffff)<<2) if word>>26==2 else None
   entries.append(dict(id=u32(row),stub=target,opcode=word,
     resolved_jump=resolved))
   case=u32(row)
   if resolved is not None and case in (8,16,17,18,19,20,21,22,24,25,26,27,32,48):
    address=resolved&0x1fffffff
    if address+4096<=0x200000:
     (o/('iop-service-'+str(case)+'.bin')).write_bytes(f.read_memory(ioram+address,4096).tobytes())
  state['iop_import_targets']=entries
  return True
a=c['symbols']['kernel_cycles_done']
probes=[Done(x) for x in {ram+a,fast+a,fast+0x80000000+a,fast+0xa0000000+a}]
gdb.execute('continue')
(o/'completion.json').write_text(json.dumps(state,indent=2))
if not state['complete']:gdb.execute('thread apply all bt 6')
gdb.execute('detach')
'''


def validate(args):
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if any((out / n).exists() for n in ('report.json', 'ee.bin', 'iop.bin')):
        raise ValueError('Use a fresh output directory to preserve previous measurements')
    elf, exe, bios = args.elf.resolve(), args.pcsx2.resolve(), args.bios.resolve()
    irx = elf.parent / 'server.irx'
    for p in (elf, exe, bios, irx):
        if not p.is_file(): raise ValueError('Missing cycle-probe input: ' + str(p))
    nm = shutil.which('llvm-nm') or shutil.which('nm')
    if not nm or not shutil.which('gdb'): raise ValueError('Cycle capture requires nm and gdb')
    symbols = {}
    for line in subprocess.check_output([nm, '-n', str(elf)], text=True).splitlines():
        m = re.fullmatch(r'([0-9a-fA-F]+)\s+\w\s+(\S+)', line)
        if m: symbols[m[2]] = int(m[1], 16)
    selected = {n: symbols[n] for n in ('kernel_cycles_done','kernel_cycles_ee','kernel_cycles_iop','_InitSys')}
    binary_hash = hashlib.sha256(exe.read_bytes()).hexdigest()
    if binary_hash != PCSX2_BINARY:
        raise ValueError('PCSX2 cycle-capture layout is verified for the pinned3c8df07 binary; calibrate the adapter for this different binary')
    host_symbols, host_sizes = {}, {}
    for line in subprocess.check_output([nm,'-S','-C',str(exe)],text=True).splitlines():
        m = re.fullmatch(r'([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+\w\s+(.+)',line)
        if m and m[3] in ('eeMem','iopMem','vtlb_private::vtlbdata','psxCpu','psxRec','Cpu','recCpu'):
            host_symbols[m[3]]=int(m[1],16);host_sizes[m[3]]=int(m[2],16)
    if host_sizes != {'eeMem':8,'iopMem':8,'vtlb_private::vtlbdata':0x102818,'psxCpu':8,'psxRec':40,'Cpu':8,'recCpu':64}:
        raise ValueError('Unexpected reference global layout')
    # MapData's final field is fastmem_base; EE Main is its allocation's first field.
    host_symbols['fastmem_offset']=host_sizes['vtlb_private::vtlbdata']-8
    # Verify the measurement ELF bypasses SDK's automatic kernel patches.
    image = elf.read_bytes()
    header = struct.unpack_from('<16sHHIIIIIHHHHHH', image)
    init = None
    for i in range(header[10]):
        ph = struct.unpack_from('<8I', image, header[5]+i*header[9])
        address = selected['_InitSys']
        if ph[0] == 1 and ph[2] <= address and address+8 <= ph[2]+ph[4]:
            at = ph[1]+address-ph[2]; init = image[at:at+8]
    if init != struct.pack('<2I',0x03e00008,0):
        raise ValueError('Expected the cycle-mode no-op _InitSys, not patched SDK startup')
    copied_bios = out / 'bios'
    copied_bios.mkdir(exist_ok=True)
    for p in (bios, bios.with_suffix('.nvm'), bios.with_suffix('.mec')):
        if p.is_file(): shutil.copyfile(p, copied_bios / p.name)
    ini = out / 'state/PCSX2/inis'
    ini.mkdir(parents=True, exist_ok=True)
    (ini/'PCSX2.ini').write_text(
        '[UI]\nSettingsVersion = 1\nSetupWizardIncomplete = false\nConfirmShutdown = false\n'
        'PauseOnFocusLoss = false\n[Folders]\nBios = '+str(copied_bios)+'\n'
        '[Filenames]\nBIOS = '+bios.name+'\n[MemoryCards]\nSlot1_Enable = false\nSlot2_Enable = false\n'
        '[EmuCore]\nHostFs = true\n[EmuCore/GS]\nRenderer = 14\n'
        '[SPU2/Output]\nBackend = Null\n[EmuCore/Speedhacks]\nEECycleRate = 0\nEECycleSkip = 0\n'
        '[Logging]\nEnableFileLogging = true\nEnableSystemConsole = true\nEnableEEConsole = true\n')
    config_path = out / 'config.json'
    config_path.write_text(json.dumps(dict(symbols=selected,host_symbols=host_symbols,exe=str(exe)), indent=2))
    script = out / 'observe.gdb.py'
    script.write_text('from pathlib import Path\nconfig_path=Path('+repr(str(config_path))+')\n'+GDB_SOURCE)
    command = ['gdb','-nx','-q','-batch','-ex',
        'python exec(compile(open('+repr(str(script))+',"rb").read(),'+repr(str(script))+',"exec"))',
        '--args',str(exe),'-batch','-nogui','-datapath',str(out/'state'),
        '-logfile',str(out/'emulog.txt'),'-fastboot','-elf',str(elf)]
    env = dict(os.environ)
    env.setdefault('QT_QPA_PLATFORM','xcb')
    if not (env.get('DISPLAY') or env.get('WAYLAND_DISPLAY')):
        raise ValueError('PCSX2 hardware Vulkan capture requires an existing display')
    inputs = [elf,irx,exe,bios] + [p for p in (bios.with_suffix('.mec'),bios.with_suffix('.nvm')) if p.is_file()]
    provenance = dict(command=command, elf=str(elf), inputs={str(p):hashlib.sha256(p.read_bytes()).hexdigest()
        for p in inputs},tool_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        scope='PCSX2 virtual cycles with original BIOS; not PS2 hardware evidence')
    (out/'command.json').write_text(json.dumps(provenance,indent=2)+'\n')
    process = None
    try:
        with (out/'gdb.log').open('wb') as log:
            process = subprocess.Popen(command,env=env,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
            try: process.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                process.send_signal(signal.SIGINT)
                process.wait(timeout=10)
        if not (out/'completion.json').exists():
            raise RuntimeError('Cycle capture did not reach completion; inspect gdb.log')
        completion = json.loads((out/'completion.json').read_text())
        if process.returncode or not completion['complete']:
            raise RuntimeError('Cycle capture incomplete; inspect gdb.log and completion.json')
        ee = parse_packet((out/'ee.bin').read_bytes(),1)
        iop = parse_packet((out/'iop.bin').read_bytes(),2)
        passed = (completion['result'] == 1 and completion['ee_recompiler'] and
                  completion['iop_recompiler'] and ee['passed'] and iop['passed'])
        report = dict(result='pass' if passed else 'differences',EE=ee,IOP=iop,
                      completion=completion,provenance=provenance,
                      note='Raw windows and empty-call differences are retained. EE values include SDK syscall stubs; blocking wait time is not kernel CPU cost.')
        (out/'report.json').write_text(json.dumps(report,indent=2)+'\n')
        if not passed: raise RuntimeError('Cycle/calibration checks failed; original output is retained')
        return report
    finally:
        if (out/'inferior.json').exists():
            pid = json.loads((out/'inferior.json').read_text())['pid']
            try: os.kill(pid,signal.SIGTERM)
            except ProcessLookupError: pass
        if process is not None and process.poll() is None:
            os.killpg(process.pid,signal.SIGTERM)
            try: process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid,signal.SIGKILL);process.wait()
