using System;
struct E { }
struct P { public int a; public string b; }
struct N { public P inner; public int c; }
class T {
    static void Main() {
        E e1 = new E(), e2 = new E();
        Console.WriteLine("stable=" + (e1.GetHashCode() == e1.GetHashCode()));
        Console.WriteLine("equal=" + (e1.GetHashCode() == e2.GetHashCode()));
        P p = new P(); p.a = 7; p.b = "x";
        P q = new P(); q.a = 7; q.b = "x";
        P r = new P(); r.a = 8; r.b = "x";
        Console.WriteLine("p_eq_q=" + (p.GetHashCode() == q.GetHashCode()));
        Console.WriteLine("p_ne_r=" + (p.GetHashCode() != r.GetHashCode()));
        N n1 = new N(); n1.inner = p; n1.c = 3;
        N n2 = new N(); n2.inner = q; n2.c = 3;
        Console.WriteLine("nested=" + (n1.GetHashCode() == n2.GetHashCode()) + "," + (n1.GetHashCode() == n1.GetHashCode()));
    }
}