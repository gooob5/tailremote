#!/usr/bin/python3
"""TailRemote: Steam launch questions on this PC, for the Steam Deck's own dialogs.
describe APPID ACTION TASK -> one JSON line (game-state prompt) for the viewer
answer APPID ACTION eula|option|cancel|continue|cloud VALUE -> apply on this PC's Steam
status APPID -> one JSON line: Steam's own view (installed, display status, launch step, running, update bytes)
cancel APPID -> cancel Steam's launch of APPID, if one is in progress
Uses Steam's local debug port (trcdp.py, 127.0.0.1:8080). Log: ~/.config/tailremote/trsteam.log"""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True  # installed, this directory belongs to the package
from trcdp import ev
LOG = os.path.expanduser("~/.config/tailremote/trsteam.log")
def log(m):
    try:
        if os.path.exists(LOG) and os.path.getsize(LOG) > 500000: os.replace(LOG, LOG + ".1")
        with open(LOG, "a") as f: f.write(time.strftime("%Y-%m-%d %H:%M:%S ") + m + "\n")
    except Exception: pass
DESCRIBE = r"""(async()=>{const A=SteamClient.Apps,a=%d,id=%d,task=%s;
const o={type:'game-state',state:'prompt',request:task,appid:String(a),actionId:String(id)};
try{const g=A.GetActiveGameActions&&await A.GetActiveGameActions();o.active=JSON.stringify(g||null).slice(0,400)}catch(e){}
try{const d=A.GetGameActionDetails&&await A.GetGameActionDetails(id);if(d)o.details=JSON.parse(JSON.stringify(d,(k,v)=>typeof v==='string'?v.slice(0,200):v))}catch(e){o.derr=String(e)}
if(task==='ShowEula'){try{o.eulas=((await A.LoadEula(a))||[]).map(e=>({id:String(e.id),version:Number(e.version)||0,url:String(e.url||'')}))}catch(e){o.err=String(e)}}
if(task==='ShowLaunchOption'){try{const r=(await A.GetLaunchOptionsForApp(a))||[];o.options=r.map(x=>{const y={};for(const k in x){const v=x[k];if(['string','number','boolean'].includes(typeof v))y[k]=typeof v==='string'?v.slice(0,160):v}return y}).slice(0,12)}catch(e){o.err=String(e)}}
return o})()"""
ANSWER = r"""(async()=>{const A=SteamClient.Apps,a=%d,id=%d,k=%s,v=%s;const r={k};
if(k==='eula'){const e=(await A.LoadEula(a))||[];for(const x of e){await A.MarkEulaAccepted(a,x.id,x.version)}r.eulas=e.length;r.ret=await A.ContinueGameAction(id,'ShowEula')}
else if(k==='option'){r.ret=await A.ContinueGameAction(id,String(v))}
else if(k==='cancel'){r.ret=await A.CancelGameAction(id)}
else if(k==='continue'){r.ret=await A.ContinueGameAction(id,v)}
else if(k==='cloud'){if(['KeepLocal','KeepRemote','IgnoreCloud'].includes(v))r.ret=await A.ContinueGameAction(id,v);else r.err='bad cloud value, nothing sent'}
else r.err='unsupported';
return JSON.stringify(r)})()"""
# Steam's display_status values: 1 launching, 4 running, 9 ready to install, 11 ready to play.
STATUS = r"""(async()=>{const A=SteamClient.Apps,a=%d,o={type:'game-state',state:'steam',appid:String(a),t:Date.now()};
const has=(v)=>Object.values(v||{}).some(x=>String(x)===String(a));
const ov=appStore.GetAppOverviewByAppID(a);
if(ov){const L=ov.per_client_data||[],pc=L.find(c=>c.client_name==='This machine'||String(c.clientid)==='0')||null;
o.installed=!!(pc?pc.installed:ov.installed);o.ds=pc?pc.display_status:ov.display_status;o.pct=pc?pc.status_percentage:null}else o.unknown=true;
try{const g=(await A.GetActiveGameActions())||[],x=g.find(has);if(x){const id=Object.keys(x).find(k=>/action/i.test(k)&&typeof x[k]==='number');
o.action={id:id?String(x[id]):'',task:String(x.strTaskName||''),ui:!!x.bWaitingForUI}}}catch(e){o.aerr=String(e).slice(0,80)}
try{o.running=(SteamUIStore.RunningApps||[]).some(r=>String(r.appid)===String(a))}catch(e){}
try{const m=downloadsStore.m_DownloadOverview,v=m&&(m.get?m.get('0'):m['0']);if(v&&String(v.update_appid)===String(a)){o.dl={};for(const k in v)if(/^update_/.test(k)&&['string','number','boolean'].includes(typeof v[k]))o.dl[k.slice(7)]=v[k]}}catch(e){}
return o})()"""
CANCEL = r"""(async()=>{const A=SteamClient.Apps,a=%d;const g=(await A.GetActiveGameActions())||[];
const x=g.find(v=>Object.values(v||{}).some(y=>String(y)===String(a)));if(!x)return 'no launch in progress';
const id=Object.keys(x).find(k=>/action/i.test(k)&&typeof x[k]==='number');if(!id)return 'no action id';
await A.CancelGameAction(x[id]);return 'cancelled action '+x[id]})()"""
def main(a):
    if len(a) >= 2 and a[0] == "skip":
        appid = int(a[1])
        if appid > 0xffffffff: appid >>= 32
        try: o = ev((CANCEL.replace("await A.CancelGameAction(x[id]);return 'cancelled action '", "await A.ContinueGameAction(x[id],'SkipShaders');return 'skipped action '")) % appid)
        except Exception as e: log(f"skip {appid}: {e}"); return 1
        log(f"skip {appid}: {o}"); print(json.dumps({"skip": o})); return 0
    if len(a) >= 2 and a[0] in ("status", "cancel"):
        appid = int(a[1])
        if appid > 0xffffffff: appid >>= 32  # non-Steam shortcut: Steam's client knows the upper half
        try:
            o = ev((STATUS if a[0] == "status" else CANCEL) % appid)
        except Exception as e:
            if a[0] != "status": log(f"{a[0]} {appid}: {e}")  # asked every second; no debug port is normal
            return 1
        if a[0] == "cancel":
            log(f"cancel {appid}: {o}"); print(json.dumps({"cancel": o})); return 0
        if not isinstance(o, dict):
            return 1
        o.pop("t", None); o["appid"] = a[1]
        print(json.dumps(o, separators=(",", ":"))[:3500]); return 0
    if len(a) >= 4 and a[0] == "describe":
        appid, act, task = int(a[1]), int(a[2]), a[3]
        try:
            o = ev(DESCRIBE % (appid, act, json.dumps(task)))
        except Exception as e:
            log(f"describe {appid} {act} {task}: {e}"); return 1
        if not isinstance(o, dict):
            log(f"describe {appid} {act} {task}: {o!r}"[:400]); return 1
        s = json.dumps(o, separators=(",", ":"))
        if len(s) > 7000:
            o.pop("active", None); o["options"] = (o.get("options") or [])[:4]; s = json.dumps(o, separators=(",", ":"))[:7000]
        log(f"describe {appid} {act} {task}: {s[:600]}")
        print(s); return 0
    if len(a) >= 5 and a[0] == "answer":
        appid, act, kind, val = int(a[1]), int(a[2]), a[3], a[4]
        try:
            r = ev(ANSWER % (appid, act, json.dumps(kind), json.dumps("" if val == "-" else val)))
        except Exception as e:
            r = f"error {e}"
        log(f"answer {appid} {act} {kind} {val}: {r}"); print(r); return 0
    print(__doc__); return 2
if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
