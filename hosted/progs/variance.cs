using System;

// Variance is a property of the TYPE PARAMETER, and it decides what an instantiation of the same
// open interface means. `IIn<in T>` maps the arguments the other way from its declaration, so an
// IIn<object> may be used where an IIn<string> is wanted -- and NOT the reverse. `IOut<out T>` maps
// them with the declaration. `IInv<T>` maps nothing: the arguments must be identical.
//
// A test that compares only the open name ("it is an IIn`1") answers TRUE to every question below
// and takes the wrong branch in half of them. The direction lives in GenericParam.Flags
// (ECMA-335 II.22.20): 1 Covariant, 2 Contravariant, 0 invariant.

interface IIn<in T> { }
interface IOut<out T> { }
interface IInv<T> { }

class Cell<T> : IIn<T>, IOut<T>, IInv<T> { }

class C
{
    static int Main()
    {
        IIn<string> inStr = new Cell<string>();
        IIn<object> inObj = new Cell<object>();
        IOut<string> outStr = new Cell<string>();
        IOut<object> outObj = new Cell<object>();
        IInv<string> invStr = new Cell<string>();

        // contravariant: the check maps the other way
        if (!(inStr is IIn<string>)) return 1;
        if (inStr is IIn<object>) return 2;
        if (!(inObj is IIn<string>)) return 3;
        if (!(inObj is IIn<object>)) return 4;

        // covariant: the check maps with the declaration
        if (!(outStr is IOut<string>)) return 5;
        if (!(outStr is IOut<object>)) return 6;
        if (outObj is IOut<string>) return 7;
        if (!(outObj is IOut<object>)) return 8;

        // invariant: only the same argument fits
        if (!(invStr is IInv<string>)) return 9;
        if (invStr is IInv<object>) return 10;

        // a cast that the variance allows must run, and one it forbids must throw
        IIn<string> viaContravariance = (IIn<string>)inObj;
        if (viaContravariance == null) return 11;
        try
        {
            IIn<object> forbidden = (IIn<object>)inStr;
            if (forbidden != null) return 12;
        }
        catch (InvalidCastException)
        {
            // the reference throws: a castclass is a promise, not a question
        }

        Console.WriteLine("ok");
        return 0;
    }
}
