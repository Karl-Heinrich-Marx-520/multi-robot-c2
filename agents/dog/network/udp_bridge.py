#!/usr/bin/env python3
import json,socket,selectors,sys
from pathlib import Path
config_path=Path(sys.argv[2]) if len(sys.argv)>2 else Path(__file__).with_name('network.json')
cfg=json.loads(config_path.read_text())
role=sys.argv[1]
if role not in ('center','dog'): raise SystemExit('Expected center or dog')
other='dog' if role=='center' else 'center'
local=('127.0.0.1',cfg[role+'_port'])
remote=(cfg[other+'_ip'],cfg[other+'_port'])
loop=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
net=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
loop.bind(('127.0.0.1',cfg[other+'_port']))
net.bind((cfg[role+'_ip'],cfg[role+'_port']))
sel=selectors.DefaultSelector();sel.register(loop,selectors.EVENT_READ);sel.register(net,selectors.EVENT_READ)
print(f'READY {role}: {local} <-> {net.getsockname()} <-> {remote}',flush=True)
while True:
 for key,_ in sel.select():
  data,addr=key.fileobj.recvfrom(65535)
  if key.fileobj is loop and addr==local: net.sendto(data,remote)
  elif key.fileobj is net and addr==remote: loop.sendto(data,local)
