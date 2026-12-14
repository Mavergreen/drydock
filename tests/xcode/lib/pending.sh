# platform: host-agnostic
# Sourced, after FX names the fixtures directory. pending NAME: 0 when FX/PENDING lists NAME, a settings fixture whose
# goldens no comparison test reads yet: its capture is planned or new, and the lift that compares it takes it off.
pending() { grep -qxF -e "$1" "$FX/PENDING" 2>/dev/null; }
