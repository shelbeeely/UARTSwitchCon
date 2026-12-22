"""MRStar Sync: Windows desktop or non-protected USB capture ambient color sender."""
import argparse
import os
import time
import urllib.request
import urllib.error
import numpy as np

def color(frame):
    # Downsample and bias toward perimeter; no images are saved or transmitted.
    a = frame[::max(1, frame.shape[0]//40), ::max(1, frame.shape[1]//64), :3]
    h,w = a.shape[:2]
    n=max(1,h//5); m=max(1,w//5)
    edge=np.concatenate((a[:n].reshape(-1,3),a[-n:].reshape(-1,3),a[n:-n,:m].reshape(-1,3),a[n:-n,-m:].reshape(-1,3)),axis=0)
    return edge.astype(float).mean(axis=0)[::-1] # BGRA/BGR -> RGB

def post(url, token, body):
    req=urllib.request.Request(url.rstrip('/')+'/sync',data=body.encode(),headers={'X-MRSync':token,'Content-Type':'text/plain'},method='POST')
    with urllib.request.urlopen(req,timeout=1.5) as r:
        r.read()

def main():
    p=argparse.ArgumentParser()
    p.add_argument('--url',required=True,help='http://ESP32 LAN IP')
    p.add_argument('--token',default=os.getenv('MRSYNC_TOKEN'))
    p.add_argument('--monitor',type=int,default=1)
    p.add_argument('--camera',type=int,help='USB HDMI capture input index, optional')
    p.add_argument('--fps',type=float,default=5)
    args=p.parse_args()
    if not args.token: p.error('set MRSYNC_TOKEN or pass --token')
    if not 1<=args.fps<=8:p.error('fps must be 1–8')
    if args.camera is None:
        import mss
        source=mss.mss()
        if not 1<=args.monitor<len(source.monitors):p.error('invalid monitor number')
        def grab():return np.asarray(source.grab(source.monitors[args.monitor]))
        close=source.close
    else:
        import cv2
        source=cv2.VideoCapture(args.camera)
        if not source.isOpened():p.error('capture device not available')
        def grab():
            ok,frame=source.read()
            return frame if ok else None
        close=source.release
    filtered=None
    try:
        while True:
            start=time.monotonic()
            frame=grab()
            if frame is not None:
                c=color(frame);filtered=c if filtered is None else filtered*.55+c*.45
                rgb=np.round(filtered).clip(0,255).astype(int)
                try:post(args.url,args.token,'rgb %d %d %d'%tuple(rgb))
                except (OSError,urllib.error.URLError) as e:print('Sync unavailable:',e)
            time.sleep(max(0,1/args.fps-(time.monotonic()-start)))
    except KeyboardInterrupt:pass
    finally:close()

if __name__=='__main__':main()
