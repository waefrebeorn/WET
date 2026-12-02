using System;
/* Two virtual methods of one arity and one name, differing only in a parameter type that is a
 * TypeDef of THIS image. The MethodDef's signature spells `class type#N` until it is resolved, and
 * the call site spells `class Ns.Y` -- so a dispatcher that compares them raw can never match an
 * exact overload and falls back to name+arity, taking whichever body it meets first. */
namespace Ov {
  class X { public override string ToString() { return "X"; } }
  class Y : X { public override string ToString() { return "Y"; } }
  class A {
    public virtual string f(X o) { return "A(X)"; }
    public virtual string f(Y o) { return "A(Y)"; }
    public virtual int this[X o] { get { return 1; } }
    public virtual int this[Y o] { get { return 2; } }
  }
  class B : A {
    public override string f(X o) { return "B(X)"; }
    public override int this[X o] { get { return 10; } }
  }
  class C : B {
    public override string f(X o) { return "C(X)"; }
    public override string f(Y o) { return "C(Y)"; }
    public override int this[X o] { get { return 100; } }
    public override int this[Y o] { get { return 200; } }
  }
  class P {
    static void Main() {
      Y y = new Y();
      X x = y;
      C c = new C();
      A a = c;
      Console.WriteLine(c.f(y) + " " + a.f(y));
      Console.WriteLine(c.f(x) + " " + a.f(x));
      Console.WriteLine(c[y] + " " + a[y]);
      Console.WriteLine(c[x] + " " + a[x]);
      A b = new B();
      Console.WriteLine(b.f(y) + " " + b.f(x) + " " + b[y] + " " + b[x]);
    }
  }
}
