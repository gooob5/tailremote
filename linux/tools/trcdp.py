import base64,json,os,socket,struct,sys,urllib.request
def ev(expr,title="SharedJSContext",port=8080):
    t=[x for x in json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json",timeout=3)) if x.get("title")==title][0]
    hp,path=t["webSocketDebuggerUrl"].split("://",1)[1].split("/",1);h,p=hp.rsplit(":",1)
    s=socket.create_connection((h,int(p)),timeout=30)
    s.sendall(f"GET /{path} HTTP/1.1\r\nHost: {hp}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
    d=b""
    while b"\r\n\r\n" not in d:d+=s.recv(4096)
    d=d.split(b"\r\n\r\n",1)[1]
    m=json.dumps({"id":1,"method":"Runtime.evaluate","params":{"expression":expr,"returnByValue":True,"awaitPromise":True}}).encode();n=len(m)
    hd=bytes([129,128|n]) if n<126 else bytes([129,254])+struct.pack(">H",n) if n<65536 else bytes([129,255])+struct.pack(">Q",n)
    k=os.urandom(4);s.sendall(hd+k+bytes(c^k[i%4] for i,c in enumerate(m)))
    def need(x):
        nonlocal d
        while len(d)<x:d+=s.recv(65536)
    f=b""
    while 1:
        need(2);ln,o=d[1]&127,2
        if ln==126:need(4);ln,o=struct.unpack(">H",d[2:4])[0],4
        elif ln==127:need(10);ln,o=struct.unpack(">Q",d[2:10])[0],10
        need(o+ln);fin,pl,d=d[0]&128,d[o:o+ln],d[o+ln:];f+=pl
        if not fin:continue
        r=json.loads(f);f=b""
        if r.get("id")==1:
            r=r.get("result",{})
            return r.get("exceptionDetails",{}).get("exception",{}).get("description") if "exceptionDetails" in r else r.get("result",{}).get("value")
if __name__=="__main__":print(json.dumps(ev(sys.argv[1],*(sys.argv[2:3] or [])),default=str)[:20000])
