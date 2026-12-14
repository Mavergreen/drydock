# platform: host-agnostic
# Sourced, after FX names the fixtures directory. pending NAME: 0 when FX/PENDING lists NAME, a settings fixture whose
# goldens no comparison test reads yet: its capture is planned or new, and the lift that compares it takes it off.
pending() { grep -qxF -e "$1" "$FX/PENDING" 2>/dev/null; }
# pending_flags FIXTURE/golden.flags.T.L.txt: 0 when FX/PENDING-FLAGS lists it, a compile line of a fixture the other
# tests read whose arguments wait on a later lift; flags_test requires flags still refuse it.
pending_flags() { grep -qxF -e "$1" "$FX/PENDING-FLAGS" 2>/dev/null; }
