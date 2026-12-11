using System;
class A { public int value; public A(int v) { value = v; } }
class B {
    static void Foo(int i, out A a) { a = new A(i); }
    static void Bar(int i, out int j) { j = i + 1; }
    static int Baz(int i) { return i + 1; }
    static void Main() {
        dynamic d = 6;
        Console.WriteLine("baz=" + Baz(d));
        int j;
        Bar(d, out j);
        Console.WriteLine("bar=" + j);
        A a;
        Foo(d, out a);
        Console.WriteLine("v=" + a.value);
    }
}
