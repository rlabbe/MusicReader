#include "detached_window.h"

#include "horizontal_tabs_widget.h"
#include "vertical_tabs_widget.h"
#include "status_bar.h"

using namespace std;

DetachedWindow::DetachedWindow(bool horizontal_tabs)
{
    setAttribute(Qt::WA_DeleteOnClose);

    if (horizontal_tabs)
        tab_widget_ = new HorizontalTabWidget(this);
    else
        tab_widget_ = new VerticalTabsWidget(this);

    tab_widget_->setTabsClosable(true);

    status_bar_ = new StatusBar(this);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(tab_widget_);
    layout->addWidget(status_bar_);
}
