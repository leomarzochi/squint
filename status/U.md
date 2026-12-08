# U: beep
- js/src/beep.ts (Beeper), config beep/vibrate (default false), via setConfig; unlock in attach()/setConfig(beep)
- beep at result emit (after engine confirm / DuplicateFilter); 250 ms min gap
- demo: Beep checkbox, default on, localStorage wse.demo.beep
- test: scanner.test.ts "beep"; npm test 95 pass, typecheck ok
- size: wrapper 30.0 KB shown, check passes (<30 KB exact)
- docs/08 updated
