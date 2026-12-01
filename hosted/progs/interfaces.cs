using System;
interface IShape { int Area(); string Name(); }
class Sq : IShape {
    int s;
    public Sq(int side) { s = side; }
    public int Area() { return s * s; }
    public string Name() { return "sq"; }
}
class Rect : IShape {
    int w, h;
    public Rect(int a, int b) { w = a; h = b; }
    public int Area() { return w * h; }
    public string Name() { return "rect"; }
}
class Program {
    static int Total(IShape[] xs) {
        int t = 0;
        for (int i = 0; i < xs.Length; i++) { t += xs[i].Area(); Console.WriteLine(xs[i].Name()); }
        return t;
    }
    static void Main() {
        IShape[] xs = new IShape[] { new Sq(3), new Rect(2, 5) };
        Console.WriteLine("total=" + Total(xs).ToString());
    }
}
