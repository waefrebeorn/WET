using System;
class D<X> { public X f; public D(X v) { f = v; } }
class T {
    static Action Make<S>(S s) { return delegate { Console.WriteLine(s); }; }
    static void ViaField<Z>(Z z) { var d = new D<Z>(z); Console.WriteLine(d.f); }
    static void Main() {
        Make(3.1415F)();
        ViaField(3.1415F);
        object o = 3.1415F; Console.WriteLine(o);
    }
}