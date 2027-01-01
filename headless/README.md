# headless

hakuX's native core on Switch 2 with no renderer, audio output or input: `sw2xbox-headless.nro`.

1. A JIT self-test (`source/selftest.c`): device loads/stores and rep movs/stos through FEX's slow path,
   recursion deep enough to wrap the call-return ring, and an unmapped load that must stop the guest
   cleanly. The title is not started if it fails.
2. The first `.iso`/`.xiso` (by name) in `sdmc:/roms/xbox` boots: title name, certificate title ID,
   entry point, sections, libraries and kernel imports are logged.
3. Every kernel export the title calls: the first 2000 one by one (arguments, result, caller), then a
   summary each second; on stop, the last 200 calls and a count per export. First touches of device
   pages are logged too.
4. It stops after 60 s (or `seconds` in the request), on + , on a guest HLT, on an access to a page with
   nothing, or on an unimplemented kernel export.

The HDD is `sdmc:/switch/sw2xbox/hdd/` (EEPROM defaults are made there on first boot). The log goes to
nxlink's stdout and `sdmc:/switch/sw2xbox/headless.log`; until the title runs each line is written
through with a 40 ms pause, so the last line before a crash names the step.

## Test agent

After the run, when its loader can chain-load (hbmenu and its netloader can), the app waits in
`sdmc:/switch/sw2xbox/agent/` (+ goes back to hbmenu): it writes `heartbeat`, and reads `request.json`:

```
{"id": "r2", "nro": "sw2xbox-headless-r2.nro", "seconds": 60}   run that NRO (in the agent folder) next
                                                                (optional "smc": "none" turns off FEX's per-instruction code checks;
                                                                 "idle": 5 stops the guest 5 s after its last kernel call)
{"id": "r3", "action": "sleep"}                                  put the console to sleep
{"id": "r4", "action": "exit"}                                   back to hbmenu
```

Each run writes `agent/finished` (`done <id> <why it stopped>`).
