#pragma once
#include <cstdint>

// Fast Inventory, "No ping delay": which packets to pass on, change or keep back (no game code; tools\openaheadtest.bat).
// The inventory key sends a request; the server answers with "open", under a window number of its choice. Here the inventory is opened
// right after the request. So the server's "open" is dropped, its number goes into the client's "close", and a close that is quicker
// than the server waits for that number. The game doesn't ask for the inventory again before the server has confirmed the close: if
// no confirmation comes, confirm() stands in for it.
class OpenAhead
{
public:
    enum class Do { Pass, Drop, DropAndClose }; // DropAndClose: and send the close kept back, with Window()
    static constexpr uint8_t kInventory = 0xFF; // container type of the player's own inventory
    static constexpr uint64_t kPatience = 5000; // ms

    void Requested(uint64_t now) { *this = {}, m_mine = m_asked = true, m_at = now; }

    // The server's "open". `shown`: a container is open here (else the early open didn't work and this one has to).
    Do Opened(uint8_t type, uint8_t window, bool shown, uint64_t now)
    {
        if (!m_asked) return Do::Pass;
        m_asked = false;
        if (type != kInventory || (!shown && !m_kept))
        {
            m_mine = false; // something else, or the usual way
            return Do::Pass;
        }
        m_window = window;
        if (!m_kept) return Do::Drop;
        m_kept = false, m_unconfirmed = true, m_at = now;
        return Do::DropAndClose;
    }

    // The client's "close"; `window` = its number, changed to the server's.
    Do Closed(uint8_t& window, uint64_t now)
    {
        if (!m_mine) return Do::Pass;
        m_mine = false;
        if (m_asked && now - m_at < kPatience)
        {
            m_kept = true, m_at = now;
            return Do::Drop;
        }
        if (!m_asked && m_window >= 0) window = static_cast<uint8_t>(m_window);
        m_asked = false, m_unconfirmed = true, m_at = now;
        return Do::Pass;
    }

    // The server's "close": it confirms ours, or closes what is open by itself (also its way of saying no).
    void ServerClosed(bool confirms)
    {
        if (confirms) m_unconfirmed = false;
        else m_asked = false;
    }

    // Every frame; true = the server never confirmed the close, do it in its place.
    bool GiveUp(uint64_t now)
    {
        if ((!m_kept && !m_unconfirmed) || now - m_at < kPatience) return false;
        *this = {};
        return true;
    }

    uint8_t Window() const { return static_cast<uint8_t>(m_window); }

private:
    bool m_mine = false;        // the open inventory is the one opened early
    bool m_asked = false;       // the server hasn't answered the request
    bool m_kept = false;        // a close waits for that answer
    bool m_unconfirmed = false; // our close was sent, the server hasn't confirmed it
    int m_window = -1;
    uint64_t m_at = 0;
};
