using System;
public class A<T> {
    public U CustomDelegate<U>(out U u) { u = default(U); return default(U); }
}
public static class P {
    static void Foo<Z>() {
        dynamic a = new A<Z>();
        Z z;
        a.CustomDelegate(out z);
        Console.WriteLine("in foo");
    }
    public static void Main() {
        Foo<int>();
        Console.WriteLine("done");
    }
}
