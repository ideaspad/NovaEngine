using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

public static class CircuitArt {
    static string dir;
    static Bitmap bmp;
    static Graphics g;
    static Color C(string color) {return ColorTranslator.FromHtml("#"+color);}
    static void Init(int w=120,int h=120) {
        bmp=new Bitmap(w,h);g=Graphics.FromImage(bmp);
        g.SmoothingMode=SmoothingMode.AntiAlias;
        g.TextRenderingHint=System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
    }
    static void Save(string id) {
        g.Dispose();bmp.Save(Path.Combine(dir,id+".png"),ImageFormat.Png);bmp.Dispose();
    }
    static void Box(string color,int x,int y,int w,int h,int k=0) {
        using(var f=new SolidBrush(C(color))) {
            if(k==0)g.FillRectangle(f,x,y,w,h);
            else g.FillPolygon(f,new Point[]{new Point(x+k,y),new Point(x+w-k,y),new Point(x+w,y+k),
                new Point(x+w,y+h-k),new Point(x+w-k,y+h),new Point(x+k,y+h),new Point(x,y+h-k),new Point(x,y+k)});
        }
    }
    static void Line(string c,int width,params int[] points) {
        Point[] path=new Point[points.Length/2];
        for(int i=0;i<path.Length;i++)path[i]=new Point(points[2*i],points[2*i+1]);
        using(var p=new Pen(C(c),width)) g.DrawLines(p,path);
    }
    static void Dot(string c,int x,int y,int r) {
        using(var f=new SolidBrush(C(c)))g.FillEllipse(f,x-r,y-r,r*2,r*2);
    }
    static void Text(string s,int x,int y,int size,string c,bool italic=false) {
        using(var font=new Font("Arial",size,italic?FontStyle.Italic|FontStyle.Bold:FontStyle.Bold,GraphicsUnit.Pixel))
        using(var f=new SolidBrush(C(c)))
        using(var a=new StringFormat()) {
            a.LineAlignment=a.Alignment=StringAlignment.Center;
            g.DrawString(s,font,f,x,y,a);
        }
    }
    static void Tile(){
        Init();g.Clear(C("10192e"));
        Box("2d4057",2,2,116,116,9);Box("223149",4,5,112,111,7);
        foreach(int x in new[]{14,106})foreach(int y in new[]{14,106})Dot("3a4a60",x,y,3);
        Box("2c3e56",53,58,14,4);Box("2c3e56",58,53,4,14);
    }
    static void Chip(bool on){
        Init();string casing=on?"44ecba":"ffb941",shade=on?"1a966f":"cd5e28";
        Box("090f23",8,12,104,103,16);
        Box(shade,9,5,102,102,13);
        Box(casing,9,4,102,92,16);
        Box(on?"afffeb":"fff0a2",23,6,74,5,2);
        Box(shade,21,17,78,70,10);Box(on?"103e43":"60353b",27,21,66,60,10);
        if(on)Line(casing,12,39,50,54,65,82,36);
        else Line(casing,14,66,29,49,52,70,52,55,74);
        Save(on?"lit":"cell");
    }
    static void Button(string name,string s,bool main=false){
        int w=main?440:280,h=main?152:116;Init(w,h);
        Box(main?"18877d":"324873",2,8,w-4,h-10,22);
        Box(main?"60f3c4":"6e93c0",2,2,w-4,h-17,22);
        Box(main?"60f3c4":"263c63",6,6,w-12,h-25,18);
        Text(s,w/2,h/2-6,main?55:42,main?"112c3d":"defaff");
        Save(name);
    }
    public static void Run(string folder){
        dir=folder;Directory.CreateDirectory(dir);
        Init(1,1);g.Clear(Color.White);Save("white");
        Tile();Save("floor");
        Tile();Box("354a65",3,3,114,114,14);Box("6482a6",3,3,114,94,14);Box("465f83",7,9,106,86,12);
        Box("344c70",19,20,82,60,8);Box("4c6789",22,24,76,55,7);
        Line("6482a6",4,25,26,94,26);Box("111e3b",36,104,48,6);
        foreach(int i in new[]{16,104})Dot("95b3be",i,15,3);
        Save("wall");
        Tile();Dot("183241",60,60,48);Dot("49dfbb",60,60,40);Dot("174555",60,60,33);
        foreach(int i in new[]{11,89}){Box("67ecca",i,51,20,18,3);Box("67ecca",51,i,18,20,3);}
        Dot("57fadc",60,60,11);Save("target");
        Init();Box("0c1428",15,85,90,28,11);Box("779cc7",31,72,58,30,7);
        foreach(int i in new[]{15,83})Box("5fe3ff",i,78,22,22,6);
        Line("75c9fa",6,60,32,60,13,75,13);Dot("ff8b72",75,13,8);
        Box("5897df",9,25,102,58,17);Box("d4fcff",10,21,100,56,16);
        Box("112339",19,30,82,39,14);
        foreach(int i in new[]{42,78})Box("41fafa",i-6,38,12,22,5);
        Box("405778",48,81,24,8);Save("hero");
        Chip(false);Chip(true);
        Init(136,136);Box("233757",2,9,132,126,24);Box("80a9d7",2,2,132,124,24);
        Box("374e73",6,6,124,116,20);Line("d5f5ff",17,35,78,68,45,101,78);Save("up");
        Button("undo","UNDO");Button("reset","RESET");Button("next","NEXT   >",true);Button("replay","REPLAY",true);
        Init(560,136);Text("CIRCUIT",280,63,108,"79f7d4",true);Save("title");
        Init(560,72);Text("WASD   /   ARROWS   /   TAP",280,36,31,"95b9d5");Save("hint");
        Init(32,32);Line("ffffff",6,16,0,16,32);Line("ffffff",6,0,16,32,16);Save("spark");
        Init(960,540);g.Clear(C("10182d"));
        for(int i=0;i<960;i+=16)for(int j=0;j<540;j+=16)Dot("21304a",i,j,1);
        Box("334866",24,46,568,448,22);Box("0e172b",27,49,562,442,19);
        Box("141d35",606,0,354,540);
        Box("293d57",606,0,2,540);
        Text("PUSH THE CELLS ONTO THE SOCKETS",308,24,18,"b4c8e9");
        Line("405774",2,54,515,232,515);Line("405774",2,384,515,562,515);
        foreach(int i in new[]{0,1,2})Box("64eed7",277+i*24,511,15,8,2);
        Save("backdrop");
    }
}
