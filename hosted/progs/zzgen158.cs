using System;
using System.Reflection;
class X {
    int Boom () { throw new OverflowException ("xyz"); }
    public static void Main () {
        try { typeof (X).GetMethod ("Boom", BindingFlags.NonPublic | BindingFlags.Instance).Invoke (new X (), null); }
        catch (TargetInvocationException e) {
            Console.WriteLine ("tie msg=" + e.Message);
            Console.WriteLine ("inner=" + (e.InnerException == null ? "null" : e.InnerException.GetType ().FullName + " " + e.InnerException.Message));
        }
    }
}
