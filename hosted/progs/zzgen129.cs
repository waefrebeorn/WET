using System;
public class A<T> {
    public void Plain(out int x) { x = 7; }
    public U Custom<U>(out U u) { u = default(U); return default(U); }
}
public static class P {
    static void Foo<Z>() {
        dynamic a = new A<Z>();
        int z;
        a.Plain(out z);
        Console.WriteLine("plain z=" + z);
        a.Custom(out z);
        Console.WriteLine("custom z=" + z);
    }
    public static void Main() { Foo<int>(); Console.WriteLine("done"); }
}
