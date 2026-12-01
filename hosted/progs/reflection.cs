using System;
using System.Reflection;

enum Color { Red = 1, Green = 2 }

struct Pt { public int X, Y; public Pt(int x, int y) { X = x; Y = y; } }

class Base { public virtual string Who() { return "Base"; } }
class Derived : Base { public override string Who() { return "Derived"; } }

class Program
{
    // Reflection reads metadata, and metadata is exactly what this interpreter already parses:
    // a type's name, its base chain, its fields, its enum literals.
    static void Main()
    {
        Console.WriteLine(typeof(int).Name);
        Console.WriteLine(typeof(string).FullName);
        Console.WriteLine(typeof(Color).IsEnum);
        Console.WriteLine(typeof(Pt).IsValueType);
        Console.WriteLine(typeof(Base).IsClass);

        object o = 42;
        Console.WriteLine(o.GetType().Name);
        o = "text";
        Console.WriteLine(o.GetType() == typeof(string));

        Base b = new Derived();
        Console.WriteLine(b.Who());
        Console.WriteLine(b.GetType().Name);
        Console.WriteLine(b is Base);
        Console.WriteLine(b is Derived);

        Console.WriteLine(typeof(Color).Name);
        Console.WriteLine(Enum.GetNames(typeof(Color)).Length);
        Color c = Color.Green;
        Console.WriteLine(c.ToString());
        Console.WriteLine((int)c);

        Type t = typeof(Pt);
        Console.WriteLine(t.Name);
        Console.WriteLine(t.IsSealed);
        Console.WriteLine(typeof(int).IsPrimitive);
        Console.WriteLine(typeof(int[]).IsArray);
        Console.WriteLine(typeof(int).BaseType.Name);
    }
}
