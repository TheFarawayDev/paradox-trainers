package net.osaris.alchemist.descriptors;

// Stands in for the game in CheckStart: the loader looks for a class of this name. The methods have the
// shapes of some of the methods the helper changes, with made-up contents.
public class Container {
    public static int damaged;
    public Object entity = this;

    public boolean useOxygen(float amount) {
        for (int i = 0; i < 3; i++) if (amount > i + 100) return true;
        return false;
    }

    public float askCraft(float time, Object item) {
        long wide = (long) time;
        return wide == 7 ? -1 : time + 1;
    }

    public void requestConsumeElement(int slot) {
        damaged += slot;
    }

    public static int getMaxPerSlot(Container of) {
        try {
            return of.entity == null ? 1 : 100;
        } catch (RuntimeException e) {
            return 0;
        }
    }
}
