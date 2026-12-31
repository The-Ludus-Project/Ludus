#include "internal/disclosure_button.h"
#include "internal/graph_properties_layout.h"
#include "design_tokens.h"
#include <QtWidgets>
#include <cstdio>
using namespace ludus::editor;
static void Settle(){ for(int i=0;i<4;++i){ QApplication::processEvents(); QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);} }
struct Section{ DisclosureButton* header; QWidget* content; QWidget* box=nullptr; };
enum Mode{ Current, RowVisible, Boxed, NoWrapOuter };
static QWidget* Settings(QWidget* p){ QWidget* w=new QWidget(p); auto* f=new QFormLayout(w); f->setRowWrapPolicy(QFormLayout::WrapAllRows); f->setContentsMargins(0,0,0,0);
 auto* help=new QLabel("Settings are shader constants. Save and rebuild to apply changes.",w); help->setWordWrap(true); help->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); AddGraphPropertiesHelp(*f,*help);
 f->addRow("Exposure",new QDoubleSpinBox(w)); f->addRow("Shadows",new QCheckBox(w)); for(int r=0;r<f->rowCount();++r) if(auto* i=f->itemAt(r,QFormLayout::LabelRole)) if(auto* l=qobject_cast<QLabel*>(i->widget())){ l->setWordWrap(true); l->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);} return w; }
static QWidget* Modes(QWidget* p){ QWidget* w=new QWidget(p); auto* f=new QFormLayout(w); f->setRowWrapPolicy(QFormLayout::WrapLongRows); f->setContentsMargins(0,0,0,0);
 auto* m=new QLabel("Choose a configuration for both modes.",w); m->setWordWrap(true); m->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); for(const char* n:{"RGB","Wave"}){ auto* c=new QComboBox(w); c->addItems({"None","Default","Geometric"}); f->addRow(n,c);} AddGraphPropertiesHelp(*f,*m); return w; }
static Section Add(QFormLayout& form, QWidget& parent, const char* title, QWidget* content, Mode mode){
 if(mode==Current||mode==NoWrapOuter) return {&AddGraphDisclosureSection(form,parent,title,*content,false),content};
 auto* h=new DisclosureButton(title,&parent);
 if(mode==RowVisible){ form.addRow(h); form.addRow(content); form.setRowVisible(content,false); QObject::connect(h,&QToolButton::toggled,content,[&form,content](bool e){form.setRowVisible(content,e);}); return {h,content}; }
 auto* box=new QWidget(&parent); auto* v=new QVBoxLayout(box); v->setContentsMargins(0,0,0,0); v->setSpacing(design::SPACING_SMALL); v->addWidget(h); v->addWidget(content); content->setVisible(false); QObject::connect(h,&QToolButton::toggled,content,[content](bool e){content->setVisible(e);}); form.addRow(box); return {h,content,box}; }
static void Run(Mode mode,const char* name,int points,int height){
 QFont font=QApplication::font(); font.setPointSize(points); QApplication::setFont(font);
 QWidget window; auto* outer=new QVBoxLayout(&window); outer->setContentsMargins(0,0,0,0); auto* scroll=new QScrollArea(&window); scroll->setWidgetResizable(true); outer->addWidget(scroll);
 auto* panel=new QWidget(scroll); auto* v=new QVBoxLayout(panel); auto* form=new QFormLayout; form->setRowWrapPolicy(mode==NoWrapOuter?QFormLayout::DontWrapRows:QFormLayout::WrapLongRows); form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow); form->setFormAlignment(Qt::AlignLeft|Qt::AlignTop); form->setContentsMargins(0,0,0,0); form->setHorizontalSpacing(design::SPACING_MEDIUM); form->setVerticalSpacing(design::SPACING_SMALL);
 v->setSpacing(design::SPACING_SMALL); v->addLayout(form); v->addWidget(&MakeGraphPropertiesSeparator(*panel)); auto* summary=new QLabel("Inputs: none. Outputs: color.",panel); summary->setWordWrap(true); summary->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred); v->addWidget(summary); v->addWidget(new QPushButton("Add Node",panel)); v->addStretch();
 scroll->setWidget(panel); window.resize(460,height); window.show(); Settle();
 Section s=Add(*form,*panel,"Graph settings",Settings(panel),mode); AddGraphPropertiesGrid(*qobject_cast<QFormLayout*>(s.content->layout()),*panel);
 Section m=Add(*form,*panel,"Render modes",Modes(panel),mode); AddGraphPropertiesGrid(*qobject_cast<QFormLayout*>(m.content->layout()),*panel); Settle();
 auto show=[&](const char* state){ auto r=[&](QWidget* w){ return QRect(w->mapTo(panel,QPoint()),w->size()); }; QRect a=r(s.header),b=r(m.header),c=r(s.content),d=r(m.content); bool bad=a.height()!=s.header->sizeHint().height()||b.height()!=m.header->sizeHint().height()||a.intersects(b)||(s.content->isVisible()&&(c.intersects(b)||c.height()<s.content->minimumSizeHint().height()));
  std::printf("%-3s %-11s %2dpt h%d %-16s settings y=%d h=%d | content y=%d h=%d | modes y=%d h=%d | content y=%d h=%d\n",bad?"BAD":"ok",name,points,height,state,a.y(),a.height(),c.y(),c.isEmpty()?0:c.height(),b.y(),b.height(),d.y(),d.height()); return b; };
 QRect first=show("collapsed"); s.header->setChecked(true); Settle(); QRect one=show("settings open"); m.header->setChecked(true); Settle(); QRect two=show("both open"); m.header->setChecked(false); Settle(); show("modes closed"); s.header->setChecked(false); Settle(); QRect last=show("all closed");
 if(one!=two) std::printf("BAD %s header moved when opened: y %d -> %d\n",name,one.y(),two.y()); if(first!=last) std::printf("BAD %s header did not return\n",name);
}
int main(int c,char** v){ QApplication app(c,v); std::printf("Qt %s\n",qVersion()); struct{Mode m;const char* n;} modes[]={{Current,"current"},{NoWrapOuter,"no-wrap"},{RowVisible,"row-visible"},{Boxed,"boxed"}}; for(auto x:modes) for(int p:{9,13}) for(int h:{760}) Run(x.m,x.n,p,h); return 0; }
