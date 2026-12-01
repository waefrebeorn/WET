using System;
class Box<T> {
    T v;
    public Box(T x) { v = x; }
    public T Get() { return v; }
    public string Show() { return "box:" + v.ToString(); }
}
class Program {
    static T Pick<T>(T a, T b, bool first) { return first ? a : b; }
    static void Main() {
        Box<int> bi = new Box<int>(42);
        Box<string> bs = new Box<string>("hi");
        Console.WriteLine(bi.Get().ToString());
        Console.WriteLine(bs.Show());
        Console.WriteLine(Pick(3, 9, false).ToString());
        Console.WriteLine(Pick("a", "b", true));
    }
}
