"""Bridge Hyperion NG 2.1+ (including Android TV / HDMI grabbers) to MRStar Sync."""
import argparse, json, os, time, urllib.request
def main():
    p=argparse.ArgumentParser()
    p.add_argument('--hyperion',required=True,help='http://HYPERION:8090')
    p.add_argument('--hyperion-token',default=os.getenv('HYPERION_TOKEN',''))
    p.add_argument('--instance',type=int,default=0)
    p.add_argument('--url',required=True,help='http://ESP32')
    p.add_argument('--token',default=os.getenv('MRSYNC_TOKEN'))
    a=p.parse_args()
    if not a.token:p.error('MRSYNC_TOKEN required')
    payload=json.dumps({'command':'instance-data','subcommand':'getLedSnapshot','instance':a.instance,'tan':1}).encode()
    try:
        while True:
            begin=time.monotonic()
            try:
                hdr={'Content-Type':'application/json'}
                if a.hyperion_token:hdr['Authorization']='Bearer '+a.hyperion_token
                req=urllib.request.Request(a.hyperion.rstrip('/')+'/json-rpc',data=payload,headers=hdr)
                with urllib.request.urlopen(req,timeout=1.5) as r:result=json.load(r)
                leds=result.get('info',{}).get('leds',[])
                if not result.get('success') or not leds:raise ValueError('No LED snapshot')
                rgb=[max(0,min(255,round(sum(x[i] for x in leds)/len(leds)))) for i in range(3)]
                req=urllib.request.Request(a.url.rstrip('/')+'/sync',data=('rgb %d %d %d'%tuple(rgb)).encode(),headers={'X-MRSync':a.token,'Content-Type':'text/plain'})
                with urllib.request.urlopen(req,timeout=1.5) as r:r.read()
            except (OSError,ValueError,KeyError,TypeError) as e:print('Sync unavailable:',e)
            time.sleep(max(0,.25-(time.monotonic()-begin)))
    except KeyboardInterrupt:pass
if __name__=='__main__':main()
