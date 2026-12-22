"""Prototype: inject script messages into a running game.
python -I fr_inject.py <pid> <receiver-script-hash> <msg-raw-hex(0x48 bytes, memory order)> [...more msgs]
1. learns the message bus from the first delivery through 0x158f80 (rcx=bus, rdx=channel, r8=msg)
2. walks every channel's subscribers ([bus+0x180] heads, [bus+0x1c0] nodes of 0x20:
   +8 slot -> receiver (+0x18 = script hash), +0x10 callback, +0x18 next)
3. on the next game-thread call of 0x158f80 or 0x387fe0, delivers the messages to the channel
   whose subscribers carry the given script hash."""
import frida, sys, time
pid, rcvhash = int(sys.argv[1]), sys.argv[2]
msgs = [bytes.fromhex(m.replace(" ", "")) for m in sys.argv[3:]]
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var deliver = new NativeFunction(base.add(0x158f80), 'int64', ['pointer', 'uint64', 'pointer']);
var bus = null, pending = null, busy = false, buses = {};
function walk(bus) {
  var heads = bus.add(0x180).readPointer(), nodes = bus.add(0x1c0).readPointer(), out = {};
  var nch = bus.add(0x188).readU64().toNumber() / 16;
  for (var ch = 0; ch < nch; ch++) {
    var idx; try { idx = heads.add(8 + ch * 16).readS64(); } catch (e) { break; }
    if (idx > 100000) continue;
    var n = 0;
    while (idx >= 0 && n < 64) {
      var node = nodes.add(idx * 32);
      try {
        var slot = node.add(8).readPointer(); var rcv = slot; var h = rcv.add(0x18).readU64().toString(16);
        (out[h] = out[h] || {})[ch] = 1;
      } catch (e) {}
      try { idx = node.add(0x18).readS64(); } catch (e) { break; } n++;
    }
  }
  return out;
}
function flush() {
  if (!pending || busy) return;
  busy = true;
  var p = pending; pending = null;
  p.msgs.forEach(function (m) {
    var buf = Memory.alloc(0x60); buf.writeByteArray(m);
    var r = deliver(p.bus, p.ch, buf);
    send('delivered on channel ' + p.ch + ' -> ' + r);
  });
  busy = false;
}
var CB = base.add(0xa81420);
Interceptor.attach(base.add(0x158f80), { onEnter: function (a) {
  {
    try {
      var idx = a[0].add(0x180).readPointer().add(8 + a[1].toInt32() * 16).readS64();
      if (idx >= 0) {
        var cb = a[0].add(0x1c0).readPointer().add(idx * 32 + 0x10).readPointer();
        if (cb.equals(CB) && !buses[a[0]]) { buses[a[0]] = a[0]; send('script bus ' + a[0] + ' (channel ' + a[1] + ')'); }
      }
    } catch (e) {}
  }
  flush(); } });
Interceptor.attach(base.add(0x387fe0), { onEnter: function (a) { flush(); } });
function scanBuses() {
  var v = base.add(0xb8f870), pat = [];
  for (var i = 0; i < 8; i++) { pat.push(('0' + v.and(0xff).toInt32().toString(16)).slice(-2)); v = v.shr(8); }
  var want = base.add(0x9f940), n = 0;
  Process.enumerateRanges({protection: 'rw-', coalesce: false}).forEach(function (r) {
    for (var off = 0; off < r.size; off += 0x8000000) {
      var len = Math.min(0x8000000, r.size - off);
      try { Memory.scanSync(r.base.add(off), len, pat.join(' ')).forEach(function (m) {
        try { if (m.address.add(0x170).readPointer().equals(want) && !buses[m.address]) { buses[m.address] = m.address; n++; } } catch (e) {}
      }); } catch (e) {}
    }
  });
  return n;
}
function chanForKey(bus, key) {
  var heads = bus.add(0x180).readPointer(), nch = bus.add(0x188).readU64().toNumber() / 16;
  for (var ch = 0; ch < nch; ch++) if (heads.add(ch * 16).readU64().equals(key)) return ch;
  return -1;
}
rpc.exports = {
  key: function (b, k) { return chanForKey(ptr(b), uint64(k)); },
  scan: function () { return scanBuses(); },
  find: function (h) { for (var k in buses) { var m = walk(buses[k]); if (m[h]) return [buses[k].toString(), Object.keys(m[h]).map(Number)]; } return null; },
  queue: function (b, ch, msgs) { pending = {bus: ptr(b), ch: ch, msgs: msgs}; }
};
"""
s = frida.attach(pid)
sc = s.create_script(js)
sc.on("message", lambda m, d: print(m.get("payload", m), flush=True))
sc.load()
api = sc.exports_sync
import os
print("buses found by scan:", api.scan(), flush=True)
t0 = time.time(); hit = None
want = rcvhash.lower().replace("0x", "").lstrip("0")
while time.time() - t0 < 240 and not hit:
    time.sleep(1.0)
    hit = api.find(want)
if not hit:
    sys.exit("receiver %s not found on any script bus seen" % rcvhash)
bus_, chans = hit
print("receiver on bus", bus_, "channels", chans, flush=True)
import struct as _st
key = _st.unpack_from("<Q", msgs[0], 0)[0]
kc = api.key(bus_, str(key))
print("channel for message type %016x: %d (receiver channels %s)" % (key, kc, chans), flush=True)
ch = kc if kc >= 0 else chans[int(os.environ.get('CHAN_PICK', '0'))]
api.queue(bus_, ch, [list(m) for m in msgs])
time.sleep(5)
s.detach()
