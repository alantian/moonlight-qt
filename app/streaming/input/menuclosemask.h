#pragma once

// Buttons that closed the in-stream menu (or were held when it closed) must not reach the host:
// the menu consumed them, and the host was sent a neutral state when the menu opened. Without a
// mask, the next state sent for the pad (a stick move, another button, the Steam Controller
// resync after the menu) would press them on the host until they are released.
//
// Each slot records its held buttons when the menu closes; those stay out of every state sent
// until each one is released. A button released once is no longer masked, so pressing it again
// reaches the host as usual. Kept free of SDL so it can be tested alone.
namespace MenuCloseMask
{
    // The mask for a slot when the menu closes: everything it holds now
    static inline int onMenuClosed(int heldButtons)
    {
        return heldButtons;
    }

    // The buttons of the slot the host may see. Drops released buttons from the mask first, so a
    // button let go once (even without a state sent in between) is never masked again.
    static inline int visible(int heldButtons, int& mask)
    {
        mask &= heldButtons;
        return heldButtons & ~mask;
    }

    // A press or release of the button after the menu closed: no longer masked. A release ends
    // the hold; a press means a release was missed (e.g. while the window had no focus), so the
    // held press is a new one the host should see.
    static inline void onButtonEvent(int& mask, int buttonFlag)
    {
        mask &= ~buttonFlag;
    }
}
