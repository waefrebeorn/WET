// Statics of a generic type are per INSTANTIATION (ECMA-335 I.8.9.2): `Foo<int>.n` and
// `Foo<string>.n` are different variables, and each instantiation runs the .cctor once.
using System;

class Foo<T> {
    public static int n;
    public static string tag;
    static Foo () { tag = "init"; }
    public static int Bump () { return ++n; }
    public static string Both () { return n + "|" + tag; }
}

class P {
    static void Main () {
        Foo<int>.Bump ();
        Foo<int>.Bump ();
        Foo<string>.Bump ();
        Console.WriteLine (Foo<int>.Both ());
        Console.WriteLine (Foo<string>.Both ());
        Console.WriteLine (Foo<int>.Both ());
    }
}
