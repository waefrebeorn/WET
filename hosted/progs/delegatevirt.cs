using System;
class B { public virtual string F() { return "B"; } }
class D : B { public override string F() { return "D"; } }
delegate string G();
class P {
  static void Main() {
    B b = new D();
    G g = new G(b.F);
    Console.WriteLine(g());
    D d = new D();
    G g2 = new G(d.F);
    Console.WriteLine(g2());
    G g3 = new G(new B().F);
    Console.WriteLine(g3());
    B b2 = new B();
    G g4 = b2.F;
    Console.WriteLine(g4());
  }
}
