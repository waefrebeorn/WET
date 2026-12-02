using System;

struct Money {
  public readonly int Cents;
  public Money(int c) { Cents = c; }
  public static Money operator +(Money a, Money b) { return new Money(a.Cents + b.Cents); }
  public static Money operator *(Money a, int k) { return new Money(a.Cents * k); }
  public static bool operator ==(Money a, Money b) { return a.Cents == b.Cents; }
  public static bool operator !=(Money a, Money b) { return a.Cents != b.Cents; }
  public static implicit operator decimal(Money m) { return m.Cents / 100m; }
  public static explicit operator int(Money m) { return m.Cents; }
  public override bool Equals(object o) { return o is Money && ((Money)o).Cents == Cents; }
  public override int GetHashCode() { return Cents; }
  public override string ToString() { return "$" + Cents; }
}

class Program {
  static void Main() {
    var a = new Money(150);
    var b = new Money(250);
    Console.WriteLine("add=" + (a + b) + " mul=" + (a * 3) + " eq=" + (a == b) + " ne=" + (a != b));
    Console.WriteLine("impl=" + ((decimal)a) + " expl=" + ((int)b));
    decimal d = a;
    Console.WriteLine("implicit=" + d.ToString("F2"));
    int? n = null;
    Console.WriteLine("coalesce=" + (n ?? -1) + " is=" + (n is int) + " has=" + n.HasValue);
    if (n == null) n = 7;   // `??=` is C# 8; csc 4.0.30319 is C# 5
    Console.WriteLine("assign=" + n);
    object o = "text";
    Console.WriteLine("as=" + (o as string).Length + " is=" + (o is string) + " isint=" + (o is int));
    int x = 5;
    x += 2 * 3;
    x -= 1;
    Console.WriteLine("compound=" + x + " inc=" + (x++) + " now=" + x);
    try { int big2 = int.MaxValue; big2 = checked(big2 + 1); Console.WriteLine("no"); }
    catch (OverflowException) { Console.WriteLine("overflow"); }
    unchecked { int wrap = int.MaxValue + 1; Console.WriteLine("wrap=" + wrap); }
    Console.WriteLine("tern=" + (x > 3 ? "big" : "small") + " neg=" + (-x));
    Console.WriteLine("shift=" + (1 << 10) + " mod=" + (17 % 5) + " div=" + (17 / 5) + " fd=" + (17.0 / 5));
    Console.WriteLine("logic=" + (true & false) + " " + (true | false) + " " + (true ^ true) + " " + (!false));
    Console.WriteLine("bits=" + (0xF0 & 0x3C) + " " + (0xF0 | 0x0F) + " " + (0xFF ^ 0x0F) + " " + (~0));
    Console.WriteLine("cmp=" + (1 < 2) + (2 <= 2) + (3 > 2) + (3 >= 4) + (1 == 1) + (1 != 1));
  }
}
