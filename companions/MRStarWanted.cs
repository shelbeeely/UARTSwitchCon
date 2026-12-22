using System;
using System.IO;
using System.Net;
using System.Threading;
using GTA;

// ScriptHookVDotNet v3; story mode only. Reads wanted level, never changes game state.
public class MRStarWanted : Script
{
    private readonly string url, token;
    private volatile int wanted;
    private volatile bool stopped;
    private readonly Thread sender;
    public MRStarWanted()
    {
        string path = Path.Combine("scripts", "MRStarWanted.ini");
        if (!File.Exists(path)) return;
        string[] lines = File.ReadAllLines(path);
        if (lines.Length < 2) return;
        url = lines[0].Trim().TrimEnd('/') + "/sync";
        token = lines[1].Trim();
        Interval = 200;
        Tick += (s,e) => { wanted = Math.Max(0, Math.Min(5, Game.Player.WantedLevel)); };
        Aborted += (s,e) => { stopped=true; };
        sender = new Thread(SendLoop) { IsBackground = true };
        sender.Start();
    }
    private void SendLoop()
    {
        while (!stopped)
        {
            try
            {
                var req = (HttpWebRequest)WebRequest.Create(url);
                req.Method = "POST";
                req.ContentType = "text/plain";
                req.Headers["X-MRSync"] = token;
                req.Timeout = 1000;
                req.ReadWriteTimeout = 1000;
                byte[] body = System.Text.Encoding.ASCII.GetBytes("wanted " + wanted);
                req.ContentLength = body.Length;
                using (Stream s = req.GetRequestStream()) s.Write(body, 0, body.Length);
                using (var response = req.GetResponse()) { }
            }
            catch (Exception) { /* ESP32 times out stale game events automatically. */ }
            Thread.Sleep(500);
        }
    }
}
