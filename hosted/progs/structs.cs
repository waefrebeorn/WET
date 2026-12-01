using System;
struct Pt {
    public int X, Y;
    public Pt(int x, int y) { X = x; Y = y; }
    public int Sum() { return X + Y; }
    public override string ToString() { return "(" + X.ToString() + "," + Y.ToString() + ")"; }
}
class Program {
    static void Bump(ref Pt p) { p.X = p.X + 1; }
    static void Main() {
        Pt a = new Pt(1, 2);
        Bump(ref a);
        Console.WriteLine(a.ToString() + " sum=" + a.Sum().ToString());
        Pt b = a;
        b.Y = 9;
        Console.WriteLine(a.Y.ToString() + b.Y.ToString());
    }
}
