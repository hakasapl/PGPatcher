#pragma once

#include <wx/event.h>
#include <wx/string.h>

#include <utility>

class PGCheckedDragListCtrlEvtItemDragged;
wxDECLARE_EVENT(pgEVT_CDLC_ITEM_DRAGGED, // NOLINT(readability-identifier-naming)
                PGCheckedDragListCtrlEvtItemDragged);

/**
 * @brief Custom wxCommandEvent fired when an item is dragged to a new position in a PGCheckedDragListCtrl.
 */
class PGCheckedDragListCtrlEvtItemDragged : public wxCommandEvent {
private:
    long m_itemIndex;
    long m_newPosition;
    wxString m_anchorText;
    bool m_isAfterAnchor;

public:
    /**
     * @brief Construct a new PGCheckedDragListCtrlEvtItemDragged event.
     *
     * @param id Window or event ID.
     * @param item Item index of the dragged item.
     * @param pos New position where the item was dropped.
     * @param anchorText Text of the item the items were dropped on, empty for a move to the top or the bottom.
     * @param isAfterAnchor True if the items went right below that item (its bottom half), false for right above it.
     */
    explicit PGCheckedDragListCtrlEvtItemDragged(long id = wxID_ANY,
                                                 long item = -1,
                                                 long pos = -1,
                                                 wxString anchorText = { },
                                                 bool isAfterAnchor = false)
        : wxCommandEvent(pgEVT_CDLC_ITEM_DRAGGED,
                         id)
        , m_itemIndex(item)
        , m_newPosition(pos)
        , m_anchorText(std::move(anchorText))
        , m_isAfterAnchor(isAfterAnchor)
    {
    }

    // Getters.
    /**
     * @brief Get the index of the dragged item.
     *
     * @return Index of the dragged item.
     */
    [[nodiscard]] long itemIndex() const { return m_itemIndex; }
    /**
     * @brief Get the new position where the item was dropped.
     *
     * @return New position of the item.
     */
    [[nodiscard]] long newPosition() const { return m_newPosition; }
    /**
     * @brief Get the text of the item the items were dropped on: a list that shows only some of its rows places them
     * next to that item. Empty for a move to the top or the bottom of the list.
     *
     * @return Text of the item dropped on.
     */
    [[nodiscard]] const wxString& anchorText() const { return m_anchorText; }
    /**
     * @brief Get whether the items went right below the item they were dropped on, rather than right above it.
     *
     * @return True for below.
     */
    [[nodiscard]] bool isAfterAnchor() const { return m_isAfterAnchor; }

    // Required for sending with wxPostEvent.
    /**
     * @brief Create a heap-allocated copy of this event (required for wxPostEvent).
     *
     * @return Pointer to a cloned copy of this event.
     */
    [[nodiscard]] wxEvent* Clone() const override;
};
