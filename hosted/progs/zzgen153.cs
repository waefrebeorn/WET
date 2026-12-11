using System;
using System.Threading.Tasks;
class X {
    public static void Main () {
        try { throw new TaskCanceledException (); }
        catch (OperationCanceledException e) { Console.WriteLine ("caught=" + e.GetType ()); }
        try { throw new OperationCanceledException ("m"); }
        catch (OperationCanceledException e) { Console.WriteLine ("caught2=" + e.GetType ()); }
    }
}
