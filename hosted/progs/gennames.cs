using System;

/* Naming a generic type: what an OBJECT prints, and what an OPEN type prints.
 *
 * Two separate facts, both measured on the desktop CLR:
 *  - an object of an instantiation answers the CLOSED name from Object.ToString, so
 *    `new Foo<int>()` prints "Foo`1[System.Int32]" and a nested one prints the declaring type's
 *    name too -- "Foo`1+ConcatNode[System.Int32]";
 *  - an OPEN type's ToString lists its parameters by NAME -- "Foo`1[T]" -- while Name stays
 *    "Foo`1". A nested open type lists the enclosing type's parameters first, because csc writes
 *    them at the front of the nested type's own GenericParam list: "Foo`1+Bar`1[T,U]".
 *
 * Every line below was copied from the CLR's own output, not composed. */
public class Foo<T>
{
    public class Bar<U> { }
    public class Node { }
    public class ConcatNode : Node { }
    public Node GetRoot() { return new ConcatNode(); }
}

public class GI { }                      /* a plain (non-generic) type keeps its own name */

class GN
{
    static void Main()
    {
        /* an object prints its closed name */
        Console.WriteLine(new Foo<int>());
        Console.WriteLine(new Foo<string>());
        Console.WriteLine(new Foo<int>.ConcatNode());
        Console.WriteLine((new Foo<int>()).GetRoot());
        Console.WriteLine(new GI());

        /* "" + object goes through the same ToString */
        Console.WriteLine("" + new Foo<string>());
        Console.WriteLine(new Foo<int>().GetType().ToString());

        /* an OPEN type's ToString carries the parameters' names; Name does not */
        Console.WriteLine(typeof(Foo<>).ToString());
        Console.WriteLine(typeof(Foo<>).Name);
        Console.WriteLine(typeof(Foo<>.Bar<>).ToString());
        Console.WriteLine(typeof(Foo<>.Node).ToString());
        Console.WriteLine(typeof(GI).ToString());

        /* a CLOSED type keeps its arguments, in ToString and in Name */
        Console.WriteLine(typeof(Foo<int>).ToString());
        Console.WriteLine(typeof(Foo<int>.Bar<string>).ToString());
        Console.WriteLine(typeof(Foo<int>.Bar<string>).Name);
    }
}
