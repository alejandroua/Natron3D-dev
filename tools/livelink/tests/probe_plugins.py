# Headless probe: list writer-related plugin IDs to diagnose missing WriteOIIO.
import NatronEngine

n = NatronEngine.natron
app = n.getInstance(0)
ids = [p for p in n.getPluginIDs() if "Write" in p or "OIIO" in p or "fxarena" in p or "SVG" in p or "Arena" in p]
print("PROBE writer/oiiio ids:", sorted(ids), flush=True)
total = len(list(n.getPluginIDs()))
print("PROBE total plugins:", total, flush=True)
