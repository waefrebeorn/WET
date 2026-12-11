using System;

interface ICovariant<out T> { T Foo { get; } }
interface IInvariant<T> : ICovariant<T> { }

class A { public virtual string Fruit { get { return "Apple"; } } }
class B : A { public override string Fruit { get { return "Banana"; } } }

class Invariant<T> : IInvariant<T> where T : new()
{
    public T Foo { get { return new T(); } }
}

public class Test
{
    public static int Main()
    {
        IInvariant<B> neither = new Invariant<B>();
        Console.WriteLine("direct=" + neither.Foo.Fruit);
        ICovariant<A> co = neither;
        Console.WriteLine("co.Foo type=" + co.Foo.GetType().Name);
        Console.WriteLine("co.Foo.Fruit=" + co.Foo.Fruit);
        ICovariant<B> cob = neither;
        Console.WriteLine("cob.Foo.Fruit=" + cob.Foo.Fruit);
        return 0;
    }
}
