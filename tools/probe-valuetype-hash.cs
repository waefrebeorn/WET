using System;
struct S { }
struct P { public int a; public string b; }
class C { }
class T {
    static void Main() {
        S s1 = new S(), s2 = new S();
        Console.WriteLine("s1=" + s1.GetHashCode() + " s2=" + s2.GetHashCode() + " again=" + s1.GetHashCode());
        P p = new P(); p.a = 7; p.b = "x";
        P q = new P(); q.a = 7; q.b = "x";
        Console.WriteLine("p=" + p.GetHashCode() + " q=" + q.GetHashCode() + " again=" + p.GetHashCode());
        C c = new C();
        Console.WriteLine("c_same=" + (c.GetHashCode() == c.GetHashCode()));
    }
}