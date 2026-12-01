using System;

struct Money : IEquatable<Money>, IComparable<Money>
{
    public int Cents;
    public Money(int c) { Cents = c; }

    public static Money operator +(Money a, Money b) { return new Money(a.Cents + b.Cents); }
    public static bool operator ==(Money a, Money b) { return a.Cents == b.Cents; }
    public static bool operator !=(Money a, Money b) { return a.Cents != b.Cents; }
    public static bool operator <(Money a, Money b) { return a.Cents < b.Cents; }
    public static bool operator >(Money a, Money b) { return a.Cents > b.Cents; }

    public bool Equals(Money o) { return Cents == o.Cents; }
    public override bool Equals(object o) { return o is Money && Equals((Money)o); }
    public int CompareTo(Money o) { return Cents.CompareTo(o.Cents); }
    public override int GetHashCode() { return Cents; }
    public override string ToString() { return Cents + "c"; }
}

class Program
{
    static T Id<T>(T v) { return v; }

    static void Main()
    {
        Money a = new Money(150);
        Money b = new Money(250);
        Money c = a + b;
        Console.WriteLine(c.ToString());
        Console.WriteLine((a == b).ToString() + (a < b).ToString() + (c > b).ToString());

        object boxed = c;
        Console.WriteLine((boxed is Money).ToString());
        Money back = (Money)boxed;
        Console.WriteLine(back.Cents.ToString());

        Money d = default(Money);
        Console.WriteLine(d.ToString());

        Money[] all = { b, a, c };
        Array.Sort(all);
        Console.WriteLine(all[0].ToString() + "," + all[1].ToString() + "," + all[2].ToString());

        Console.WriteLine(Id(42).ToString() + Id("s"));
    }
}
