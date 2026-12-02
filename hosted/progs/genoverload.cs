using System;

/* A generic method beside a non-generic one, both with no parameters.
 *
 * The two differ only in their RETURN type and their arity, and a call site's signature cannot
 * always spell the return type -- it may be written in another image, so the runtime compares
 * names and gives up (a '#' in the spelling) when it cannot. That escape let a body returning
 * nothing answer a call that returns a value: `f.Bar<int>()` ran `Bar()` and printed "Bar" twice.
 * Void is never unknown. */
interface IFoo
{
    void Bar();
    int Bar<T>();
}

class Foo : IFoo
{
    public void Bar() { Console.WriteLine("Bar"); }
    public int Bar<T>() { Console.WriteLine("Bar<T>"); return 42; }
}

class Over
{
    /* the same shape without an interface receiver: three overloads, same arity */
    static void Pick() { Console.WriteLine("Pick()"); }
    static string Pick<T>() { Console.WriteLine("Pick<T>()"); return "s"; }
    static double Pick(object o) { Console.WriteLine("Pick(object)"); return 1.0; }

    static void Main()
    {
        Foo f = new Foo();
        f.Bar();
        int n = f.Bar<int>();
        Console.WriteLine(n);

        Pick();
        string s = Pick<int>();
        Console.WriteLine(s);
        double d = Pick("x");
        Console.WriteLine(d);
    }
}
