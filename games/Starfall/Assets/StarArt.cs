using System;
using System.IO;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
public class StarArt {
 static string dest;
 static Graphics g;
 static Bitmap b;
 static bool alt;
 static Random rnd;
 static Color C(string c) {return ColorTranslator.FromHtml("#"+c);}
 static SolidBrush F(string c,int a=255) {return new SolidBrush(Color.FromArgb(a,C(c)));}
 static void Init(int w=96,int h=96) {
    b=new Bitmap(w,h);g=Graphics.FromImage(b);
    g.SmoothingMode=SmoothingMode.AntiAlias; g.TextRenderingHint=System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
 }
 static void Save(string s) {g.Dispose();b.Save(Path.Combine(dest,s+".png"), ImageFormat.Png);b.Dispose();}
 static void P(string c,params int[] points) {
    Point[] p=new Point[points.Length/2];for(int i=0;i<p.Length;i++)p[i]=new Point(points[2*i], points[2*i+1]);
    using(var f=F(c))g.FillPolygon(f,p);
 }
 static void L(string c,float width,float x,float y,float dx,float dy,int a=255) {
    using(var pen=new Pen(Color.FromArgb(a,C(c)),width))g.DrawLine(pen,x,y,dx,dy);
 }
 static void E(string c,int x,int y,int w,int h,int a=255) {using(var f=F(c,a))g.FillEllipse(f,x,y,w,h);}
 static void Shade(string c1,string c2,int x,int y,int w,int h,bool round=false) {
    using(var f=new LinearGradientBrush(new Rectangle(x,y,w,h),C(c1),C(c2),90f)){
      if(round)g.FillEllipse(f,x,y,w,h);else g.FillRectangle(f,x,y,w,h);
    }
 }
 static void Star(int x,int y,int r,string color) {
    int k=Math.Max(1,r/5);
    P(color,x,y-r,x+k,y-k,x+r,y,x+k,y+k,x,y+r,x-k,y+k,x-r,y,x-k,y-k);
 }
 static void Sky(){
    Init(960,540);
    Shade("040b22",alt?"2b1556":"112f65",0,0,960,540);
    for(int i=0;i<360;i++){
      int x=rnd.Next(-120,1050),r=rnd.Next(10,158);
      int y=300-x/4+(int)(Math.Sin(x/140.0)*78)+rnd.Next(-48,48);
      E((i%4==1)? "296ab1":"5753a7",x-r,y-r,2*r,2*r,4);
    }
    for(int i=0;i<760;i++){
      int x=rnd.Next(960),y=rnd.Next(510),s=rnd.Next(1,3);
      E(i%3==0?"60baff":"c4efff",x,y,s,s,rnd.Next(44,229));
      if(i%40==0)Star(x,y,rnd.Next(3,8),"e3ffff");
    }
    for(int i=0;i<8;i++){
      int x=rnd.Next(1000),y=rnd.Next(40,370);
      L("95e5ff",1,x,y,x+79,y-41,130);L("e0ffff",2,x,y,x+12,y-6,155);
    }
    g.TranslateTransform(869,160);g.RotateTransform(-24);
    for(int j=12;j>0;j--)E("3493cb",-112-j*3,-112-j*3,224+6*j,224+6*j,10);
    Shade(alt?"ffb782":"7de9fa","244493",-112,-112,224,224,true);
    E("131e54",-90,-82,200,191,164);
    for(int i=0;i<32;i++)using(var pen=new Pen(Color.FromArgb(90,C(i%4==0?"ffeeef":"a397eb")),i%3+1))
        g.DrawArc(pen,-193-i,-22-i/2,386+2*i,44+i,0,180);
    g.ResetTransform();
    Shade("fba877","b54d91",70,132,84,84,true);E("362055",78,146,78,72,200);
    Star(135,131,13,"fff9d5");
    for(int j=0;j<4;j++){
      int prev=463;
      for(int x=-22;x<980;){
         int nx=x+rnd.Next(16,72),y=520+j*24-rnd.Next(90)-(int)(105*Math.Pow(Math.Abs(nx-480)/480.0,4));
         P(new[]{"31407a","1e2d66","0f204b","091634"}[j],x,prev,nx,y,nx,550,x,550);
         L("6893ef",1,x,prev,nx,y,150);prev=y;x=nx;
      }
    }
    Save("sky");
 }
 static void Text(string s,int x,int y,int size,string c,string font="Arial",bool italic=false) {
    using(var ft=new Font(font,size,FontStyle.Bold|(italic?FontStyle.Italic:FontStyle.Regular),GraphicsUnit.Pixel))
    using(var f=F(c))
    using(var sf=new StringFormat()){sf.Alignment=StringAlignment.Center;sf.LineAlignment=StringAlignment.Center;
      g.DrawString(s,ft,f,new PointF(x,y),sf);}
 }
 static void Panel(string name,string title,string top,string info,string foot,string accent){
    Init(576,224);
    P(accent,0,26,26,0,550,0,576,26,576,198,550,224,26,224,0,198);
    P("08152e",3,27,27,3,549,3,573,27,573,197,549,221,27,221,3,197);
    for(int i=0;i<5;i++){
       L(accent,3,30+i*9,32,37+i*9,20);
       L(accent,3,502+i*9,32,509+i*9,20);
    }
    Text(top,288,27,19,accent,"Consolas");
    Star(56,92,14,"ffc75c");Star(520,92,14,"ffc75c");
    Text(title,290,94,68,"265193","Arial",true);
    Text(title,286,89,68,"f1fcff","Arial",true);
    L("273e63",2,60,137,516,137);
    Text(info,288,163,23,accent);
    Text(foot,288,194,19,"bcd6eb");
    Save(name);
 }
 static void Button(string name,string text){
    Init(240,72);
    P("15658d",0,16,16,0,224,0,240,16,240,56,224,72,16,72,0,56);
    P("5ff4d4",0,16,16,0,224,0,240,16,240,49,224,65,16,65,0,49);
    L("b7fff1",3,17,2,223,2);
    P("05243b",24,21,42,33,24,45);
    Text(text,133,33,26,"06243a");
    Save(name);
 }
 static void Sprites(){
    Init(1,1);g.Clear(Color.White);Save("white");
    Init();
    P("0b1e4b",48,0,64,38,91,63,95,87,62,77,55,89,41,89,34,77,1,87,5,63,32,38);
    P("75ddfa",48,9,89,65,92,80,60,66,48,79,36,66,4,80,7,65);
    for(int i=0;i<2;i++){
       P("4670a8",48,9,25,66,8,75,12,65,30,46);
       P("f9fdff",48,4,48,78,36,74,28,58,33,29);
       P("ffd665",14,53,20,41,23,64,14,72);
       P("00b0d3",32,70,42,74,36,95);
       P("b2ffff",34,70,40,73,36,86);
       g.TranslateTransform(96,0);g.ScaleTransform(-1,1);
    }
    P("0d3261",48,18,59,44,55,59,48,64,41,59,37,44);
    P("1dcabf",48,24,56,44,48,55,40,44);
    P("bdfdf4",48,24,48,43,40,44);
    P("ff9846",40,69,56,69,48,85);Save("ship");
    Init();
    P("defdff",48,2,88,39,48,94,8,39);
    P("00ffda",48,10,81,39,48,85,15,39);
    P("076bb4",81,39,48,85,58,39);
    P("34a6df",15,39,48,85,39,39);
    P("dbfff9",48,10,39,39,15,39);
    Star(72,19,16,"ffffff");Save("gem");
    Init();
    P("ff863e",9,24,29,6,62,4,88,29,93,55,76,83,38,92,10,74,3,44);
    P("bd4760",12,29,34,10,63,13,85,34,88,55,73,80,38,85,13,70,8,43);
    P("84304d",11,42,41,62,58,27,79,27,88,55,73,80,38,85,13,70);
    E("642442",22,23,25,22);E("642442",50,48,23,27);E("ff874f",26,58,10,11);
    L("ffcb68",5,15,25,34,9);L("ffcb68",4,34,9,60,7);Save("rock");
    Init();
    P("fb5285",1,16,32,31,64,31,95,16,85,55,61,67,48,87,35,67,11,55);
    P("691751",8,28,34,40,62,40,88,28,80,48,48,76,16,48);
    E("ff9a52",26,20,44,47);E("3a193e",30,24,36,37);E("ff356b",35,31,26,22);
    Star(48,43,13,"ffefba");Save("drone");
    Init();Star(48,48,47,"ffffff");Save("spark");
    Init();E("ff5884",4,12,48,51);E("ff5884",44,12,48,51);
    P("ff5884",6,47,90,47,48,91);
    L("ffd4de",6,15,36,26,23);Save("heart");
    Init();E("0b1c39",2,2,92,92);
    L("a9fff2",13,35,26,35,70);L("a9fff2",13,61,26,61,70);Save("pause");
 }
 public static void Relay(string folder) {
    dest=folder;
    Directory.CreateDirectory(dest);
    Panel("title","ORBIT","T W I N   A R C A D E","Relay   /   Tap twice on beat. Make two pairs.","Gate   /   Tap four times before time runs out.","57e2dc");
    Panel("won","VICTORY","O R B I T   A R C A D E","Course complete","Try the other challenge from the menu.","8cfc9f");
    Panel("lost","TIME UP","O R B I T   A R C A D E","The launch window closed","Watch the timer and try again.","ff6688");
    Button("start","RELAY");Button("retry","MENU");Button("resume","GATE");
 }
 public static void Run(string folder) {
   foreach(string suffix in new[]{"p","q"}){
     alt=suffix=="q";rnd=new Random(601);
     dest=Path.Combine(folder,suffix);
     Directory.CreateDirectory(dest);
     Sky();Sprites();
     Panel("title","STARFALL","S T E L L A R   R U N","Collect 6 crystals in 25 seconds","Tap left or right to steer. Dodge the meteors.","57e2dc");
     Panel("won","VICTORY","F L I G H T   L O G","Crystal cargo secured","Try a perfect run with all 8 crystals.","8cfc9f");
     Panel("lost","TRY AGAIN","F L I G H T   L O G","Mission incomplete","Follow the crystals and avoid the red rocks.","ff6688");
     Panel("paused","PAUSED","F L I G H T   H O L D","Your flight is on standby","Tap left or right to change lanes.","ffd16b");
     Button("start","LAUNCH");Button("retry","PLAY AGAIN");Button("resume","RESUME");
   }
 }
}
